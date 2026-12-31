using System.Windows;
using System.Windows.Controls;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>Optional bonus movies; no commands, shell associations or pack code.</summary>
public sealed class CinematicWindow : Window
{
    public CinematicWindow(IReadOnlyList<CinematicPack.Clip> clips)
    {
        Title = "Installed cinematics"; Width = 960; Height = 680;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        var panel = new DockPanel { Margin = new Thickness(12) };
        var choices = new ComboBox { ItemsSource = clips, DisplayMemberPath = "Title", Margin = new Thickness(0, 0, 0, 10) };
        DockPanel.SetDock(choices, Dock.Top);
        panel.Children.Add(choices);
        var controls = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 10, 0, 0) };
        DockPanel.SetDock(controls, Dock.Bottom);
        panel.Children.Add(controls);
        var player = new MoviePlayer();

        void AddButton(string label, Action clicked)
        {
            var button = new Button { Content = label, Padding = new Thickness(16, 6, 16, 6), Margin = new Thickness(0, 0, 10, 0) };
            button.Click += (_, _) => clicked();
            controls.Children.Add(button);
        }
        AddButton("Play", player.Play);
        AddButton("Pause", player.Pause);
        AddButton("Restart", player.Restart);
        AddButton("Close", Close);

        player.Failed += message => MessageBox.Show(this, message, "Movie playback failed");
        choices.SelectionChanged += (_, _) =>
        {
            if (choices.SelectedItem is CinematicPack.Clip clip) player.Open(clip.Source);
        };
        Closed += (_, _) => player.Dispose();
        panel.Children.Add(player);
        Content = panel;
        choices.SelectedIndex = 0;
    }
}
