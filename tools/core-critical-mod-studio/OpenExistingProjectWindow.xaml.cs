using System.Windows;

namespace CoreCriticalModStudio;

/// <summary>
/// Asks whether to open the project that is already in the folder chosen for a new one. The
/// dialog result is true for "Open it"; the other button, Esc and closing the window all mean
/// "Choose another folder".
/// </summary>
public partial class OpenExistingProjectWindow : Window
{
    public OpenExistingProjectWindow(string folder)
    {
        InitializeComponent();
        FolderText.Text = folder;
    }

    private void OpenClick(object sender, RoutedEventArgs e) => DialogResult = true;
}
