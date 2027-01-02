using System.Globalization;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;
using Microsoft.Win32;

namespace CoreCriticalModStudio;

/// <summary>
/// Collects a local donor model file and fallback colour/UV options behind the
/// donor-import feature guard, validating Blender 5.2.2 availability before launch.
/// </summary>
public partial class DonorImportWindow : Window
{
    private readonly ModStudioSettings studioSettings;

    public DonorImportOptions? Options { get; private set; }

    internal Func<string?> PickSourceFile { get; set; }

    public DonorImportWindow(ModStudioSettings settings)
    {
        DonorImportFeature.RequireEnabled();
        studioSettings = settings ?? throw new ArgumentNullException(nameof(settings));
        InitializeComponent();
        PickSourceFile = ShowFilePicker;
        UpdateBlenderHint();
        Loaded += (_, _) => SourcePathBox.Focus();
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

    private void InputsChanged(object sender, EventArgs e)
    {
        if (ErrorMessage is not null) ErrorMessage.Text = "";
        UpdateBlenderHint();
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

    private void ConfirmImport(object sender, RoutedEventArgs e)
    {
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

    private static string? SelectedTag(ComboBox picker)
    {
        if (picker.SelectedItem is ComboBoxItem item && item.Tag is string tag && !string.IsNullOrEmpty(tag))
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
}
