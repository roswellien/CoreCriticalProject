using System.Collections.ObjectModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>
/// The saved screenshots as tiles, and a carousel for the open one. It reads the disk only while
/// it is on screen, and forgets its pictures when the player leaves the page.
/// </summary>
public partial class PhotoGalleryPanel : UserControl
{
    // WPF's wrap panel builds every tile it is given, so a big collection is added in parts.
    private const int TilesPerStep = 60;
    private static readonly TimeSpan RefreshInterval = TimeSpan.FromSeconds(2);

    // One stay on the page. Work that finishes after its visit ended is thrown away.
    private sealed class Visit
    {
        public bool IsListing;
        public bool IsLoadingPreviews;
        public bool HasListed;
    }

    private readonly DispatcherTimer _refreshTimer;
    private readonly ObservableCollection<PhotoTile> _tiles = [];
    private PhotoLibrary? _library;
    private PhotoFileActions _actions = new();
    private Func<PhotoKeyGuide>? _readKeys;
    private Visit? _visit;
    private IReadOnlyList<PhotoEntry> _photos = [];
    private PhotoEntry? _openPhoto;
    private int _openIndex;
    private BitmapSource? _openImage; // the open photo at full size, once it has loaded

    public PhotoGalleryPanel()
    {
        InitializeComponent();
        Tiles.ItemsSource = _tiles;
        _refreshTimer = new DispatcherTimer { Interval = RefreshInterval };
        _refreshTimer.Tick += async (_, _) => await RefreshAsync();
        IsVisibleChanged += (_, _) =>
        {
            if (IsVisible) StartVisit();
            else EndVisit();
        };
    }

    /// <summary>Says where the photos are. Call before the panel is first shown.</summary>
    /// <param name="readKeys">Runs off the UI thread each time the page opens.</param>
    public void Connect(string dataRoot, Func<PhotoKeyGuide> readKeys, PhotoFileActions actions)
    {
        _library = new PhotoLibrary(dataRoot);
        _readKeys = readKeys;
        _actions = actions;
    }

    private async void StartVisit()
    {
        if (_library == null || _readKeys == null) return;
        var visit = _visit = new Visit();
        TxtEmpty.Text = "No screenshots yet.";
        _refreshTimer.Start();
        await RefreshAsync();
        var keys = await Task.Run(_readKeys);
        if (visit != _visit) return;
        TxtEmpty.Text = "No screenshots yet. " +
            $"Press {keys.ScreenshotKey} during a mission to save one.";
    }

    private void EndVisit()
    {
        _visit = null;
        _refreshTimer.Stop();
        CloseCarousel();
        ShowStatus("");
        _photos = [];
        _tiles.Clear();
        TxtEmpty.Visibility = Visibility.Collapsed;
    }

    private async Task RefreshAsync()
    {
        var visit = _visit;
        var isMinimised = Window.GetWindow(this)?.WindowState == WindowState.Minimized;
        if (visit == null || visit.IsListing || isMinimised) return;

        var photosBefore = _photos;
        visit.IsListing = true;
        IReadOnlyList<PhotoEntry> listed;
        try { listed = await Task.Run(_library!.List); }
        finally { visit.IsListing = false; }

        // A delete that finished meanwhile makes this list out of date: the next one is right.
        var isOutOfDate = visit != _visit || !ReferenceEquals(photosBefore, _photos);
        if (isOutOfDate || (visit.HasListed && listed.SequenceEqual(_photos))) return;
        visit.HasListed = true;
        ApplyPhotos(listed);
    }

    private void ApplyPhotos(IReadOnlyList<PhotoEntry> photos)
    {
        _photos = photos;
        TxtEmpty.Visibility = photos.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        ShowTiles(Math.Max(TilesPerStep, _tiles.Count));
        UpdateCarousel();
        AddTilesNearEnd();
    }

    // Changes only the tiles that differ, so the others keep their pictures and the page its place.
    private void ShowTiles(int count)
    {
        var wanted = _photos.Take(count).ToArray();
        var wantedSet = wanted.ToHashSet();
        foreach (var stale in _tiles.Where(tile => !wantedSet.Contains(tile.Photo)).ToArray())
            _tiles.Remove(stale);
        for (var index = 0; index < wanted.Length; index++)
        {
            var isInPlace = index < _tiles.Count && _tiles[index].Photo == wanted[index];
            if (!isInPlace) _tiles.Insert(index, new PhotoTile(wanted[index]));
        }
        _ = LoadPreviewsAsync();
    }

    private async Task LoadPreviewsAsync()
    {
        var visit = _visit;
        if (visit == null || visit.IsLoadingPreviews) return;
        visit.IsLoadingPreviews = true;
        // One at a time: a game may be running and needs the processor more.
        while (visit == _visit && _tiles.FirstOrDefault(tile => !tile.IsLoaded) is { } next)
        {
            var preview = await Task.Run(() => PhotoLibrary.LoadPreview(next.Photo));
            next.SetPreview(preview);
        }
        visit.IsLoadingPreviews = false;
    }

    private void TileScroll_ScrollChanged(object sender, ScrollChangedEventArgs e) =>
        AddTilesNearEnd();

    // Also called when the photos change: a new one pushes the oldest tile out, and a window that
    // fits every tile never scrolls to bring it back.
    private void AddTilesNearEnd()
    {
        if (!TilesView.IsVisible) return; // the open photo hides the tiles; closing it checks again
        TileScroll.UpdateLayout();
        var distanceToEnd =
            TileScroll.ExtentHeight - TileScroll.VerticalOffset - TileScroll.ViewportHeight;
        var isNearEnd = distanceToEnd < TileScroll.ViewportHeight;
        if (isNearEnd && _tiles.Count < _photos.Count) ShowTiles(_tiles.Count + TilesPerStep);
    }

    private void Tile_Click(object sender, RoutedEventArgs e)
    {
        var tile = (PhotoTile)((FrameworkElement)sender).DataContext;
        OpenPhoto(IndexOf(tile.Photo));
    }

    private int IndexOf(PhotoEntry photo)
    {
        for (var index = 0; index < _photos.Count; index++)
            if (_photos[index].Path == photo.Path) return index;
        return -1;
    }

    private async void OpenPhoto(int index)
    {
        if (index < 0 || index >= _photos.Count) return;
        var photo = _openPhoto = _photos[index];
        _openImage = null;
        ShowStatus("");
        TxtUnreadable.Visibility = Visibility.Collapsed;
        // The small picture stands in until the full one is read.
        FullImage.Source = _tiles.FirstOrDefault(tile => tile.Photo == photo)?.Preview;
        UpdatePosition(index);
        TilesView.Visibility = Visibility.Collapsed;
        Carousel.Visibility = Visibility.Visible;
        Carousel.Focus();

        var image = await Task.Run(() => PhotoLibrary.LoadFull(photo));
        // Held arrow keys start several loads, which can finish in any order.
        if (!ReferenceEquals(photo, _openPhoto)) return;
        _openImage = image;
        FullImage.Source = image;
        TxtUnreadable.Visibility = image == null ? Visibility.Visible : Visibility.Collapsed;
        BtnCopy.IsEnabled = image != null;
    }

    private void UpdatePosition(int index)
    {
        _openIndex = index;
        var saved = _photos[index].SavedUtc.ToLocalTime();
        TxtPosition.Text = $"{index + 1} of {_photos.Count}   {saved:g}";
        BtnPrevious.IsEnabled = index > 0;
        BtnNext.IsEnabled = index < _photos.Count - 1;
        BtnCopy.IsEnabled = _openImage != null;
    }

    // The list changed under the open photo: it may have moved, been rewritten or gone.
    private void UpdateCarousel()
    {
        if (_openPhoto == null) return;
        var index = IndexOf(_openPhoto);
        if (index >= 0 && _photos[index] == _openPhoto) UpdatePosition(index);
        else if (index >= 0) OpenPhoto(index);
        else if (_photos.Count > 0) OpenPhoto(Math.Min(_openIndex, _photos.Count - 1));
        else CloseCarousel();
    }

    private void CloseCarousel()
    {
        _openPhoto = null;
        _openImage = null;
        FullImage.Source = null;
        Carousel.Visibility = Visibility.Collapsed;
        TilesView.Visibility = Visibility.Visible;
    }

    private void ReturnToTiles()
    {
        var index = _openIndex;
        ShowStatus("");
        CloseCarousel();
        // The arrow keys can reach photos whose tiles haven't been added yet.
        if (index >= _tiles.Count) ShowTiles(index + 1);
        AddTilesNearEnd();
        UpdateLayout();
        if (Tiles.ItemContainerGenerator.ContainerFromIndex(index) is FrameworkElement tile)
            tile.MoveFocus(new TraversalRequest(FocusNavigationDirection.First));
    }

    // Before WPF's own handling, which would use the arrows to move the focus between buttons.
    private void Carousel_PreviewKeyDown(object sender, KeyEventArgs e)
    {
        e.Handled = true;
        switch (e.Key)
        {
            case Key.Left: OpenPhoto(_openIndex - 1); break;
            case Key.Right: OpenPhoto(_openIndex + 1); break;
            case Key.Escape: ReturnToTiles(); break;
            case Key.Delete: DeleteOpenPhoto(); break;
            default: e.Handled = false; break;
        }
    }

    private void BtnBack_Click(object sender, RoutedEventArgs e) => ReturnToTiles();
    private void BtnPrevious_Click(object sender, RoutedEventArgs e) => OpenPhoto(_openIndex - 1);
    private void BtnNext_Click(object sender, RoutedEventArgs e) => OpenPhoto(_openIndex + 1);
    private void BtnDelete_Click(object sender, RoutedEventArgs e) => DeleteOpenPhoto();

    private void BtnCopy_Click(object sender, RoutedEventArgs e)
    {
        if (_openImage is not { } image) return;
        TryAction("copy the photo", () =>
        {
            _actions.CopyImage(image);
            ShowStatus("Copied the photo.");
        });
    }

    private void BtnShowInFolder_Click(object sender, RoutedEventArgs e)
    {
        if (_openPhoto is not { } photo) return;
        TryAction("open the folder", () => _actions.ShowInFolder(photo.Path));
    }

    private void DeleteOpenPhoto()
    {
        if (_openPhoto is not { } photo) return;
        var owner = Window.GetWindow(this);
        // The page keeps refreshing behind the question, so use the photo it was asked about.
        if (!_actions.ConfirmDelete(owner)) return;
        TryAction("delete the photo", () =>
        {
            var wasDeleted = _library!.Delete(photo, _actions, owner);
            if (wasDeleted) ApplyPhotos(_photos.Where(other => other.Path != photo.Path).ToArray());
        });
    }

    private void TryAction(string description, Action action)
    {
        try
        {
            ShowStatus("");
            action();
        }
        // The clipboard, Explorer and the shell report failure with ExternalException types.
        catch (Exception error) when (error is IOException or UnauthorizedAccessException
            or ExternalException or InvalidOperationException)
        {
            ShowStatus($"Could not {description}. {error.Message}");
        }
    }

    private void ShowStatus(string text)
    {
        TxtStatus.Text = text;
        TxtStatus.Visibility = text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
    }
}
