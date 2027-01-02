using System.ComponentModel;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio;

/// <summary>What the name window answered.</summary>
internal enum NewProjectDialogResult
{
    Cancel,
    Create,
    ChooseAnotherFolder
}

/// <summary>One answer of the name window: what to do, and the typed name.</summary>
internal sealed record NewProjectChoice(NewProjectDialogResult Result, string Name);

/// <summary>
/// What the name window is asked: its title, the folder projects of this kind go into, and the
/// name that is already typed.
/// </summary>
internal sealed record NewProjectDialogRequest(string Title, string KindFolder, string InitialName);

/// <summary>
/// The small name window for New mech, New campaign, Map demo and Import map: the name, the
/// full path that will be created, the reason a name can't be used and, for a taken name,
/// "A project with this name already exists." with a button that fills in the next free name.
/// Enter creates, Esc cancels, and "Choose another folder…" has a result of its own.
/// </summary>
public partial class NewProjectWindow : Window
{
    private readonly string kindFolder;

    internal NewProjectWindow(NewProjectDialogRequest request)
    {
        kindFolder = request.KindFolder;
        InitializeComponent();
        Title = request.Title;
        NameEditor.Text = request.InitialName;
        NameEditor.SelectAll();
        Validate();
    }

    /// <summary>The answer; null while the window is open, Cancel after Esc or closing.</summary>
    internal NewProjectChoice? Choice { get; private set; }

    private void NameChanged(object sender, TextChangedEventArgs e) => Validate();

    private void Validate()
    {
        var name = NameEditor.Text;
        var reason = NewProjectFolder.CheckName(name);
        string? folderProblem = null;
        var taken = false;
        var suggestion = "";
        if (reason is null)
        {
            try
            {
                taken = NewProjectFolder.NameExists(kindFolder, name);
                if (taken)
                    suggestion = NewProjectFolder.NextFreeName(kindFolder, name);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                // A file system error shows as text in the window; it never leaves the
                // event handler.
                folderProblem = $"The folder \"{kindFolder}\" can't be read, so the name can't be "
                    + $"checked: {error.Message}";
            }
        }
        NameError.Text = reason ?? folderProblem ?? "";
        TakenRow.Visibility = taken ? Visibility.Visible : Visibility.Collapsed;
        if (taken)
            SuggestButton.Content = SuggestionText(suggestion);
        PathText.Text = kindFolder + Path.DirectorySeparatorChar + name;
        CreateButton.IsEnabled = reason is null && folderProblem is null && !taken;
    }

    // The button must fit even with the longest name, so a long name is shortened in the
    // label; the full name goes into the editor when the button is used.
    private static string SuggestionText(string nextFreeName) =>
        NewProjectFolder.TrimLabel($"Use \"{nextFreeName}\"", 40);

    private void SuggestClick(object sender, RoutedEventArgs e)
    {
        try
        {
            NameEditor.Text = NewProjectFolder.NextFreeName(kindFolder, NameEditor.Text);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            NameError.Text = $"The folder \"{kindFolder}\" can't be read, so the next free name "
                + $"can't be found: {error.Message}";
            CreateButton.IsEnabled = false;
        }
    }

    private void CreateClick(object sender, RoutedEventArgs e)
    {
        if (!CreateButton.IsEnabled) return;
        Choice = new NewProjectChoice(NewProjectDialogResult.Create, NameEditor.Text);
        Close();
    }

    private void ChooseFolderClick(object sender, RoutedEventArgs e)
    {
        Choice = new NewProjectChoice(NewProjectDialogResult.ChooseAnotherFolder, NameEditor.Text);
        Close();
    }

    private void CancelClick(object sender, RoutedEventArgs e) => Close();

    protected override void OnClosing(CancelEventArgs e)
    {
        Choice ??= new NewProjectChoice(NewProjectDialogResult.Cancel, NameEditor.Text);
        base.OnClosing(e);
    }
}
