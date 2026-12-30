using System.Windows;
using System.Windows.Controls;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

// The Photo Mode page.
public partial class MainWindow
{
    private async void BtnPhotoControls_Click(object sender, RoutedEventArgs e)
    {
        var button = (Button)sender;
        button.IsEnabled = false; // reading the keys can take a moment: don't open two windows
        try
        {
            var settings = _settingsMgr.Current;
            var keys = await Task.Run(() => PhotoKeyGuide.Read(settings, _basePath, _dataRoot));
            if (!IsVisible) return; // the launcher closed while the keys were being read
            new PhotoControlsWindow(keys) { Owner = this }.ShowDialog();
        }
        finally { button.IsEnabled = true; }
    }
}
