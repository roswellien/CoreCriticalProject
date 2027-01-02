using System.Windows;

namespace CoreCriticalModStudio;

/// <summary>
/// Says that the saved work folder is gone, for example because its drive was removed, and asks
/// where the new project goes. Esc and closing the window mean Cancel.
/// </summary>
public partial class MissingWorkFolderWindow : Window
{
    public MissingWorkFolderWindow(string workFolder)
    {
        InitializeComponent();
        FolderText.Text = workFolder;
    }

    internal MissingWorkFolderChoice Choice { get; private set; } = MissingWorkFolderChoice.Cancel;

    private void ChooseClick(object sender, RoutedEventArgs e) =>
        Answer(MissingWorkFolderChoice.ChooseFolder);

    private void PickerClick(object sender, RoutedEventArgs e) =>
        Answer(MissingWorkFolderChoice.Picker);

    private void CancelClick(object sender, RoutedEventArgs e) =>
        Answer(MissingWorkFolderChoice.Cancel);

    private void Answer(MissingWorkFolderChoice choice)
    {
        Choice = choice;
        Close();
    }
}
