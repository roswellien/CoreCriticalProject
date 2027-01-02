using System.Text.RegularExpressions;
using System.Windows;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio;

public partial class NewProjectWindow : Window
{
    public NewProjectOptions? Options { get; private set; }

    public NewProjectWindow()
    {
        InitializeComponent();
        ImportDonorChoice.Visibility = DonorImportFeature.Enabled ? Visibility.Visible : Visibility.Collapsed;
        ImportDonorChoice.IsEnabled = DonorImportFeature.Enabled;
        Loaded += (_, _) => ModelName.Focus();
    }

    private void CreateProject(object sender, RoutedEventArgs e)
    {
        if (!Regex.IsMatch(ModelName.Text, @"\A[a-z][a-z0-9_]{0,14}\z")
            || ModelName.Text is "soil" or "icon")
        {
            ValidationMessage.Text = "Enter a model name beginning with a lowercase letter, using letters, digits or underscores. soil and icon are reserved.";
            ModelName.Focus();
            return;
        }
        var choice = ChoicePicker.SelectedItem == ImportDonorChoice ? NewProjectChoice.ImportDonor
            : ChoicePicker.SelectedItem == ExampleChoice ? NewProjectChoice.HatamotoExample
            : NewProjectChoice.Empty;
        if (choice == NewProjectChoice.ImportDonor && !DonorImportFeature.Enabled)
        {
            ValidationMessage.Text = "Donor import is disabled in this Studio process.";
            return;
        }
        if (TypePicker.SelectedIndex != 0)
        {
            ValidationMessage.Text = "Only mech projects are available in this build.";
            return;
        }
        Options = new NewProjectOptions(ProjectKind.Mech, ModelName.Text, choice);
        DialogResult = true;
    }
}
