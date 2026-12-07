using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace MW3RemasterLauncher;

/// <summary>What the player chose when the saved pack folder was missing at startup.</summary>
public enum PackFolderMissingChoice
{
    Retry,
    Choose,
    UseDefault,
    StartWithoutPacks
}

/// <summary>
/// Names the missing pack folder and offers the four ways on. Closing the window counts as
/// "Start without packs", the choice that changes nothing on disk or in settings.
/// </summary>
public sealed class PackFolderMissingWindow : Window
{
    public PackFolderMissingChoice Choice { get; private set; } = PackFolderMissingChoice.StartWithoutPacks;

    public PackFolderMissingWindow(string missingFolder)
    {
        Title = "Pack folder not found";
        Width = 560;
        SizeToContent = SizeToContent.Height;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        Background = new SolidColorBrush(Color.FromRgb(23, 29, 27));
        Foreground = Brushes.WhiteSmoke;

        var panel = new StackPanel { Margin = new Thickness(24) };
        panel.Children.Add(new TextBlock
        {
            Text = "The pack folder could not be found:",
            TextWrapping = TextWrapping.Wrap
        });
        panel.Children.Add(new TextBlock
        {
            Text = missingFolder,
            TextWrapping = TextWrapping.Wrap,
            FontWeight = FontWeights.Bold,
            Margin = new Thickness(0, 6, 0, 12)
        });
        panel.Children.Add(new TextBlock
        {
            Text = "If it is on a drive that is not connected, connect it and choose Retry. " +
                "Starting without packs keeps your pack choices for when the folder is back.",
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 16)
        });

        var buttons = new WrapPanel();
        buttons.Children.Add(ChoiceButton("Retry", PackFolderMissingChoice.Retry));
        buttons.Children.Add(ChoiceButton("Choose another folder…", PackFolderMissingChoice.Choose));
        buttons.Children.Add(ChoiceButton("Use the default folder", PackFolderMissingChoice.UseDefault));
        buttons.Children.Add(ChoiceButton("Start without packs", PackFolderMissingChoice.StartWithoutPacks));
        panel.Children.Add(buttons);
        Content = panel;
    }

    private Button ChoiceButton(string text, PackFolderMissingChoice choice)
    {
        var button = new Button
        {
            Content = text,
            Padding = new Thickness(12, 7, 12, 7),
            Margin = new Thickness(0, 0, 8, 8)
        };
        button.Click += (_, _) =>
        {
            Choice = choice;
            Close();
        };
        return button;
    }
}
