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
        NameError.Text = reason ?? "";
        var taken = reason is null && NewProjectFolder.NameExists(kindFolder, name);
        TakenRow.Visibility = taken ? Visibility.Visible : Visibility.Collapsed;
        if (taken)
            SuggestButton.Content = $"Use \"{NewProjectFolder.NextFreeName(kindFolder, name)}\"";
        PathText.Text = kindFolder + Path.DirectorySeparatorChar + name;
        CreateButton.IsEnabled = reason is null && !taken;
    }

    private void SuggestClick(object sender, RoutedEventArgs e) =>
        NameEditor.Text = NewProjectFolder.NextFreeName(kindFolder, NameEditor.Text);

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
