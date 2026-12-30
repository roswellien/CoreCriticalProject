using System.Windows;

namespace CoreCriticalModStudio;

public partial class App : Application
{
    private readonly bool showMainWindow;

    public App() : this(showMainWindow: true) { }

    // Tests pass false to load the real theme without opening a window.
    public App(bool showMainWindow) => this.showMainWindow = showMainWindow;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        if (showMainWindow) new MainWindow().Show();
    }
}
