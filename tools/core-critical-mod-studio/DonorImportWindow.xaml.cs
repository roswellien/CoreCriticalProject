using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>
/// Collects a local donor model file or MechWarrior 5 install variant behind the
/// donor-import feature guard, validating Blender 5.2.2 availability for file imports
/// and loading MW5 catalogs/thumbnails off the UI thread.
/// </summary>
public partial class DonorImportWindow : Window
{
    private const string FileModeDescription =
        "Choose a local glTF/GLB, OBJ/MTL, STL, FBX or Blender file. Approved local dependencies are copied into an immutable project run.";
    private const string Mw5ModeDescription =
        "Choose a local MechWarrior 5 install folder to browse and import a mech variant into an immutable project run. Read-only; no files are written to the install.";

    private readonly ModStudioSettings studioSettings;
    private readonly SemaphoreSlim catalogGate = new(1, 1);
    private readonly CancellationTokenSource windowCts = new();
    private readonly List<DonorInstall> detectedInstalls = new();

    private CancellationTokenSource? discoveryCts;
    private CancellationTokenSource? catalogLoadCts;
    private CancellationTokenSource? thumbnailCts;
    private Mw5DonorCatalog? activeCatalog;
    private IReadOnlyList<Mw5DonorVariant> allVariants = Array.Empty<Mw5DonorVariant>();
    private int discoveryGeneration;
    private int catalogGeneration;
    private int thumbnailGeneration;
    private bool hasDiscoveredInstalls;
    private bool isDiscovering;
    private bool isLoadingCatalog;
    private bool suppressInstallSelection;
    private bool isDisposed;

    public DonorImportOptions? Options { get; private set; }

    internal Func<string?> PickSourceFile { get; set; }
    internal Func<string?> PickMw5Folder { get; set; }

    private bool IsMw5Mode => string.Equals(SelectedTag(SourceKindPicker), "mw5", StringComparison.Ordinal);

    private sealed record Mw5VariantItem(Mw5DonorVariant Variant)
    {
        public string Label => $"{Variant.Chassis} — {Variant.Variant}";
    }

    public DonorImportWindow(ModStudioSettings settings)
    {
        DonorImportFeature.RequireEnabled();
        studioSettings = settings ?? throw new ArgumentNullException(nameof(settings));
        InitializeComponent();
        PickSourceFile = ShowFilePicker;
        PickMw5Folder = ShowMw5FolderPicker;
        UpdateBlenderHint();
        UpdateImportButtonState();
        Loaded += (_, _) => SourcePathBox.Focus();
    }

    protected override void OnClosed(EventArgs e)
    {
        base.OnClosed(e);
        Volatile.Write(ref isDisposed, true);
        try { windowCts.Cancel(); }
        catch (ObjectDisposedException) { }

        _ = Task.Run(() =>
        {
            catalogGate.Wait();
            try
            {
                activeCatalog?.Dispose();
                activeCatalog = null;
            }
            finally
            {
                catalogGate.Release();
            }
        });
    }

    private void SourceKindChanged(object sender, SelectionChangedEventArgs e)
    {
        if (FileOptionsPanel is null || Mw5OptionsPanel is null) return;
        if (ErrorMessage is not null) ErrorMessage.Text = "";

        bool mw5 = IsMw5Mode;
        FileOptionsPanel.Visibility = mw5 ? Visibility.Collapsed : Visibility.Visible;
        Mw5OptionsPanel.Visibility = mw5 ? Visibility.Visible : Visibility.Collapsed;
        SourceDescriptionText.Text = mw5 ? Mw5ModeDescription : FileModeDescription;

        if (mw5)
        {
            if (!hasDiscoveredInstalls && !isDiscovering)
                _ = DiscoverInstallsAsync();
        }
        else
        {
            UpdateBlenderHint();
        }
        UpdateImportButtonState();
    }

    private void BrowseSource(object sender, RoutedEventArgs e)
    {
        var picked = PickSourceFile();
        if (!string.IsNullOrWhiteSpace(picked))
        {
            SourcePathBox.Text = picked;
            ErrorMessage.Text = "";
            UpdateBlenderHint();
        }
    }

    private void BrowseMw5Folder(object sender, RoutedEventArgs e)
    {
        var picked = PickMw5Folder();
        if (string.IsNullOrWhiteSpace(picked)) return;
        ErrorMessage.Text = "";
        _ = ValidateAndLoadManualInstallAsync(picked);
    }

    private void InputsChanged(object sender, EventArgs e)
    {
        if (ErrorMessage is not null) ErrorMessage.Text = "";
        UpdateBlenderHint();
    }

    private void Mw5InstallSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (suppressInstallSelection || Mw5InstallPicker is null) return;
        if (Mw5InstallPicker.SelectedItem is DonorInstall install)
        {
            ErrorMessage.Text = "";
            _ = LoadCatalogAsync(install);
        }
    }

    private void Mw5SearchChanged(object sender, TextChangedEventArgs e)
    {
        if (Mw5VariantList is null) return;
        ApplyVariantFilter();
    }

    private void Mw5VariantSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (Mw5VariantList is null || IncludeCockpitCheckBox is null) return;
        if (ErrorMessage is not null) ErrorMessage.Text = "";

        if (Mw5VariantList.SelectedItem is Mw5VariantItem item)
        {
            IncludeCockpitCheckBox.IsEnabled = item.Variant.CockpitAvailable;
            if (!item.Variant.CockpitAvailable) IncludeCockpitCheckBox.IsChecked = false;
            _ = LoadThumbnailAsync(item.Variant, Volatile.Read(ref catalogGeneration));
        }
        else
        {
            IncludeCockpitCheckBox.IsEnabled = false;
            IncludeCockpitCheckBox.IsChecked = false;
            Interlocked.Exchange(ref thumbnailCts, null)?.Cancel();
            Interlocked.Increment(ref thumbnailGeneration);
            Mw5ThumbnailImage.Source = null;
            Mw5ThumbnailStatus.Text = "";
        }
        UpdateImportButtonState();
    }

    private async Task DiscoverInstallsAsync()
    {
        int gen = Interlocked.Increment(ref discoveryGeneration);
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(windowCts.Token);
        CancelPrevious(ref discoveryCts, cts);
        var ct = cts.Token;

        isDiscovering = true;
        Mw5StatusText.Text = "Searching for MechWarrior 5 installs…";
        UpdateImportButtonState();

        try
        {
            var result = await Task.Run(() => DonorInstallDiscovery.Discover(), ct);
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref discoveryGeneration))
                return;

            detectedInstalls.Clear();
            detectedInstalls.AddRange(result.Candidates);
            suppressInstallSelection = true;
            try
            {
                Mw5InstallPicker.ItemsSource = null;
                Mw5InstallPicker.ItemsSource = detectedInstalls;
                Mw5InstallPicker.SelectedItem = null;
            }
            finally
            {
                suppressInstallSelection = false;
            }

            hasDiscoveredInstalls = true;
            if (detectedInstalls.Count > 0)
            {
                Mw5StatusText.Text = $"Found {detectedInstalls.Count} MW5 install(s). Select an install or browse for a folder.";
            }
            else if (result.Diagnostics.Count > 0)
            {
                Mw5StatusText.Text = $"No MW5 installs detected ({result.Diagnostics[0].Message}). Use Browse… to pick an install folder.";
            }
            else
            {
                Mw5StatusText.Text = "No MW5 installs detected. Use Browse… to pick an install folder.";
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref discoveryGeneration))
                return;
            Mw5StatusText.Text = "Install discovery failed. Use Browse… to pick an install folder.";
            ErrorMessage.Text = ex.Message;
        }
        finally
        {
            Interlocked.CompareExchange(ref discoveryCts, null, cts);
            if (!Volatile.Read(ref isDisposed) && gen == Volatile.Read(ref discoveryGeneration))
            {
                isDiscovering = false;
                UpdateImportButtonState();
            }
        }
    }

    private async Task ValidateAndLoadManualInstallAsync(string folderPath)
    {
        int gen = Interlocked.Increment(ref catalogGeneration);
        Interlocked.Increment(ref thumbnailGeneration);
        Interlocked.Exchange(ref thumbnailCts, null)?.Cancel();
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(windowCts.Token);
        CancelPrevious(ref catalogLoadCts, cts);
        var ct = cts.Token;

        BeginCatalogLoadUi("Validating MechWarrior 5 install folder…");

        try
        {
            var install = await Task.Run(() => DonorInstallDiscovery.Validate(folderPath), ct);
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref catalogGeneration))
                return;

            var existing = detectedInstalls.FirstOrDefault(
                item => item.Root.Equals(install.Root, StringComparison.OrdinalIgnoreCase));
            if (existing is null)
            {
                detectedInstalls.Add(install);
                existing = install;
            }

            suppressInstallSelection = true;
            try
            {
                Mw5InstallPicker.ItemsSource = null;
                Mw5InstallPicker.ItemsSource = detectedInstalls;
                Mw5InstallPicker.SelectedItem = existing;
            }
            finally
            {
                suppressInstallSelection = false;
            }

            await OpenCatalogCoreAsync(existing, gen, ct);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref catalogGeneration))
                return;
            await ClearActiveCatalogAsync(gen);
            if (Volatile.Read(ref isDisposed) || gen != Volatile.Read(ref catalogGeneration)) return;
            Mw5StatusText.Text = "Install folder could not be loaded.";
            ErrorMessage.Text = ex.Message;
        }
        finally
        {
            Interlocked.CompareExchange(ref catalogLoadCts, null, cts);
            if (!Volatile.Read(ref isDisposed) && gen == Volatile.Read(ref catalogGeneration))
            {
                isLoadingCatalog = false;
                UpdateImportButtonState();
            }
        }
    }

    private async Task LoadCatalogAsync(DonorInstall install)
    {
        int gen = Interlocked.Increment(ref catalogGeneration);
        Interlocked.Increment(ref thumbnailGeneration);
        Interlocked.Exchange(ref thumbnailCts, null)?.Cancel();
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(windowCts.Token);
        CancelPrevious(ref catalogLoadCts, cts);
        var ct = cts.Token;

        BeginCatalogLoadUi($"Loading MW5 catalog from {install.DisplayName}…");

        try
        {
            await OpenCatalogCoreAsync(install, gen, ct);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref catalogGeneration))
                return;
            await ClearActiveCatalogAsync(gen);
            if (Volatile.Read(ref isDisposed) || gen != Volatile.Read(ref catalogGeneration)) return;
            Mw5StatusText.Text = "MW5 catalog could not be loaded.";
            ErrorMessage.Text = ex.Message;
        }
        finally
        {
            Interlocked.CompareExchange(ref catalogLoadCts, null, cts);
            if (!Volatile.Read(ref isDisposed) && gen == Volatile.Read(ref catalogGeneration))
            {
                isLoadingCatalog = false;
                UpdateImportButtonState();
            }
        }
    }

    private async Task OpenCatalogCoreAsync(DonorInstall install, int gen, CancellationToken ct)
    {
        Mw5StatusText.Text = $"Loading MW5 catalog from {install.DisplayName}…";
        var opened = await Task.Run(() => Mw5DonorCatalog.Open(install, ct), ct);

        await catalogGate.WaitAsync();
        try
        {
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested || gen != Volatile.Read(ref catalogGeneration))
            {
                opened.Dispose();
                return;
            }
            var previous = activeCatalog;
            activeCatalog = opened;
            previous?.Dispose();
        }
        finally
        {
            catalogGate.Release();
        }

        allVariants = opened.Variants;
        ApplyVariantFilter();
        Mw5StatusText.Text = $"Loaded build {opened.BuildId} · {allVariants.Count} mech variant(s). Select a variant to import.";
    }

    private void BeginCatalogLoadUi(string statusMessage)
    {
        isLoadingCatalog = true;
        allVariants = Array.Empty<Mw5DonorVariant>();
        Mw5VariantList.ItemsSource = null;
        Mw5VariantList.SelectedItem = null;
        Mw5ThumbnailImage.Source = null;
        Mw5ThumbnailStatus.Text = "";
        IncludeCockpitCheckBox.IsEnabled = false;
        IncludeCockpitCheckBox.IsChecked = false;
        Mw5StatusText.Text = statusMessage;
        UpdateImportButtonState();
    }

    private async Task ClearActiveCatalogAsync(int expectedGen)
    {
        await catalogGate.WaitAsync();
        try
        {
            if (expectedGen != Volatile.Read(ref catalogGeneration)) return;
            activeCatalog?.Dispose();
            activeCatalog = null;
        }
        finally
        {
            catalogGate.Release();
        }
        if (Volatile.Read(ref isDisposed) || expectedGen != Volatile.Read(ref catalogGeneration)) return;
        allVariants = Array.Empty<Mw5DonorVariant>();
        Mw5VariantList.ItemsSource = null;
        Mw5VariantList.SelectedItem = null;
    }

    private void ApplyVariantFilter()
    {
        string query = Mw5SearchBox.Text.Trim();
        string? selectedId = (Mw5VariantList.SelectedItem as Mw5VariantItem)?.Variant.Id;

        var filtered = allVariants
            .Where(variant => string.IsNullOrEmpty(query)
                || variant.Chassis.Contains(query, StringComparison.OrdinalIgnoreCase)
                || variant.Variant.Contains(query, StringComparison.OrdinalIgnoreCase)
                || $"{variant.Chassis} {variant.Variant}".Contains(query, StringComparison.OrdinalIgnoreCase))
            .Select(variant => new Mw5VariantItem(variant))
            .ToList();

        Mw5VariantList.ItemsSource = filtered;
        if (selectedId is not null)
        {
            var match = filtered.FirstOrDefault(item => item.Variant.Id.Equals(selectedId, StringComparison.Ordinal));
            Mw5VariantList.SelectedItem = match;
        }
        else
        {
            Mw5VariantList.SelectedItem = null;
        }
        UpdateImportButtonState();
    }

    private async Task LoadThumbnailAsync(Mw5DonorVariant variant, int expectedCatalogGen)
    {
        int thumbGen = Interlocked.Increment(ref thumbnailGeneration);

        if (string.IsNullOrWhiteSpace(variant.ThumbnailPath))
        {
            Interlocked.Exchange(ref thumbnailCts, null)?.Cancel();
            Mw5ThumbnailImage.Source = null;
            Mw5ThumbnailStatus.Text = "No thumbnail available for this variant. You can still import it.";
            return;
        }

        using var cts = CancellationTokenSource.CreateLinkedTokenSource(windowCts.Token);
        CancelPrevious(ref thumbnailCts, cts);
        var ct = cts.Token;

        Mw5ThumbnailImage.Source = null;
        Mw5ThumbnailStatus.Text = "Loading thumbnail…";

        try
        {
            byte[]? pngBytes = await Task.Run(async () =>
            {
                await catalogGate.WaitAsync(ct).ConfigureAwait(false);
                try
                {
                    if (Volatile.Read(ref isDisposed) || activeCatalog is null
                        || expectedCatalogGen != Volatile.Read(ref catalogGeneration))
                        return null;
                    return activeCatalog.ReadThumbnail(variant, ct);
                }
                finally
                {
                    catalogGate.Release();
                }
            }, ct);

            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested
                || thumbGen != Volatile.Read(ref thumbnailGeneration)
                || expectedCatalogGen != Volatile.Read(ref catalogGeneration))
                return;

            if (pngBytes is null || pngBytes.Length == 0)
            {
                Mw5ThumbnailImage.Source = null;
                Mw5ThumbnailStatus.Text = "No thumbnail available for this variant. You can still import it.";
                return;
            }

            try
            {
                Mw5ThumbnailImage.Source = DecodePng(pngBytes);
                Mw5ThumbnailStatus.Text = "";
            }
            catch (Exception ex) when (ex is NotSupportedException or InvalidOperationException or IOException or FileFormatException)
            {
                Mw5ThumbnailImage.Source = null;
                Mw5ThumbnailStatus.Text = "Thumbnail image is unsupported or malformed. You can still import this variant.";
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            if (Volatile.Read(ref isDisposed) || ct.IsCancellationRequested
                || thumbGen != Volatile.Read(ref thumbnailGeneration)
                || expectedCatalogGen != Volatile.Read(ref catalogGeneration))
                return;
            Mw5ThumbnailImage.Source = null;
            Mw5ThumbnailStatus.Text = $"Thumbnail unavailable ({ex.Message}). You can still import this variant.";
        }
        finally
        {
            Interlocked.CompareExchange(ref thumbnailCts, null, cts);
        }
    }

    private void UpdateBlenderHint()
    {
        if (BlenderHint is null || SourcePathBox is null || UvGenerationPicker is null) return;
        string source = SourcePathBox.Text.Trim();
        string? uv = SelectedTag(UvGenerationPicker);
        bool needsBlender = !string.IsNullOrEmpty(source) && DonorImportFlow.RequiresBlender(source, uv);
        if (!needsBlender)
        {
            BlenderHint.Text = "Neutral glTF/GLB, OBJ/MTL and STL with built-in box UVs import without Blender.";
        }
        else if (string.IsNullOrWhiteSpace(studioSettings.Blender) || !File.Exists(studioSettings.Blender))
        {
            BlenderHint.Text = DonorImportFlow.SetBlenderMessage;
        }
        else
        {
            BlenderHint.Text = $"Blender 5.2.2 qualification target: {studioSettings.Blender}";
        }
    }

    private void UpdateImportButtonState()
    {
        if (ImportConfirmButton is null) return;
        if (!IsMw5Mode)
        {
            ImportConfirmButton.IsEnabled = true;
            return;
        }
        ImportConfirmButton.IsEnabled = !isDiscovering && !isLoadingCatalog
            && activeCatalog is not null && Mw5VariantList?.SelectedItem is Mw5VariantItem;
    }

    private void ConfirmImport(object sender, RoutedEventArgs e)
    {
        if (IsMw5Mode)
        {
            if (isDiscovering || isLoadingCatalog) return;
            if (activeCatalog is null)
            {
                ErrorMessage.Text = "Select a MechWarrior 5 install folder to load its mech catalog.";
                return;
            }
            if (Mw5VariantList.SelectedItem is not Mw5VariantItem item)
            {
                ErrorMessage.Text = "Select a mech variant to import.";
                Mw5VariantList.Focus();
                return;
            }
            bool includeCockpit = item.Variant.CockpitAvailable && IncludeCockpitCheckBox.IsChecked == true;
            var selection = new Mw5DonorSelection(
                activeCatalog.Install.Root,
                item.Variant.Id,
                activeCatalog.BuildId,
                includeCockpit);
            Options = new DonorImportOptions(
                SourcePath: activeCatalog.Install.Root,
                Mw5Selection: selection);
            DialogResult = true;
            return;
        }

        string source = SourcePathBox.Text.Trim();
        if (string.IsNullOrWhiteSpace(source) || !Path.IsPathFullyQualified(source))
        {
            ErrorMessage.Text = "Select an existing local model file (.glb, .gltf, .obj, .stl, .fbx, .blend).";
            SourcePathBox.Focus();
            return;
        }
        string? uv = SelectedTag(UvGenerationPicker);
        if (DonorImportFlow.RequiresBlender(source, uv)
            && (string.IsNullOrWhiteSpace(studioSettings.Blender) || !File.Exists(studioSettings.Blender)))
        {
            ErrorMessage.Text = DonorImportFlow.SetBlenderMessage;
            return;
        }
        double[]? color = ParseColorTag(SelectedTag(PlainColorPicker));
        Options = new DonorImportOptions(source, color, uv);
        DialogResult = true;
    }

    private static BitmapImage DecodePng(byte[] pngBytes)
    {
        using var stream = new MemoryStream(pngBytes, writable: false);
        var bitmap = new BitmapImage();
        bitmap.BeginInit();
        bitmap.CacheOption = BitmapCacheOption.OnLoad;
        bitmap.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
        bitmap.StreamSource = stream;
        bitmap.EndInit();
        bitmap.Freeze();
        return bitmap;
    }

    private static void CancelPrevious(ref CancellationTokenSource? slot, CancellationTokenSource next)
    {
        var previous = Interlocked.Exchange(ref slot, next);
        if (previous is null) return;
        try { previous.Cancel(); }
        catch (ObjectDisposedException) { }
    }

    private static string? SelectedTag(ComboBox? picker)
    {
        if (picker?.SelectedItem is ComboBoxItem item && item.Tag is string tag && !string.IsNullOrEmpty(tag))
            return tag;
        return null;
    }

    private static double[]? ParseColorTag(string? tag)
    {
        if (string.IsNullOrWhiteSpace(tag)) return null;
        var parts = tag.Split(',');
        if (parts.Length != 3) return null;
        return
        [
            double.Parse(parts[0], CultureInfo.InvariantCulture),
            double.Parse(parts[1], CultureInfo.InvariantCulture),
            double.Parse(parts[2], CultureInfo.InvariantCulture)
        ];
    }

    private string? ShowFilePicker()
    {
        var dialog = new OpenFileDialog
        {
            Title = "Choose donor model file",
            Filter = "Donor models|*.glb;*.gltf;*.obj;*.stl;*.fbx;*.blend|glTF/GLB|*.glb;*.gltf|OBJ|*.obj|STL|*.stl|FBX|*.fbx|Blender|*.blend"
        };
        return dialog.ShowDialog(this) == true ? dialog.FileName : null;
    }

    private string? ShowMw5FolderPicker()
    {
        var dialog = new OpenFolderDialog
        {
            Title = "Choose MechWarrior 5 install folder"
        };
        return dialog.ShowDialog(this) == true ? dialog.FolderName : null;
    }
}
