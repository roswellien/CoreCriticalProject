using System.Windows;
using System.Windows.Controls;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

// The Photo Mode page and the footer's Screenshots button.
public partial class MainWindow
{
    private readonly PhotoFileActions _photoActions = new();

    private PhotoKeyGuide ReadPhotoKeys() =>
        PhotoKeyGuide.Read(_settingsMgr.Current, _basePath, _dataRoot);

    private async void BtnPhotoControls_Click(object sender, RoutedEventArgs e)
    {
        var button = (Button)sender;
        button.IsEnabled = false; // reading the keys can take a moment: don't open two windows
        try
        {
            var keys = await Task.Run(ReadPhotoKeys);
            if (!IsVisible) return; // the launcher closed while the keys were being read
            new PhotoControlsWindow(keys) { Owner = this }.ShowDialog();
        }
        finally { button.IsEnabled = true; }
    }

    private void BtnOpenScreenshots_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var folder = PhotoLibrary.FindNextLaunchFolder(_settingsMgr.Current, _dataRoot);
            if (folder != null) _photoActions.OpenFolder(folder);
            else
                MessageBox.Show(this, "There are no screenshots yet.", "Screenshots",
                    MessageBoxButton.OK, MessageBoxImage.Information);
        }
        catch (Exception error)
        {
            MessageBox.Show(this, error.Message, "Cannot open the screenshots folder",
                MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }
}
