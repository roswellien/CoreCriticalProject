using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// What the Studio window needs from the editor of one kind of project. The window owns the rail,
/// the File menu and the save question; the section owns everything that edits the project.
/// </summary>
public interface IStudioSection
{
    /// <summary>Raised when <see cref="IsBusy"/> changes.</summary>
    event Action? BusyChanged;

    /// <summary>Raised once a project has replaced the previous one.</summary>
    event Action<StudioProject>? ProjectOpened;

    StudioProject? OpenProject { get; }
    bool HasUnsavedChanges { get; }
    bool IsBusy { get; }
    ModStudioLayout? Layout { get; set; }

    /// <summary>Saves the open project, or shows why it can't and returns false.</summary>
    bool SaveProject();

    void CloseProject();
    void ShowError(Exception error);
    void ShowStatus(string message);

    /// <summary>
    /// Starts or stops what only a visible section needs, such as a 3D view. Called again with
    /// the same value when nothing changed.
    /// </summary>
    void SetActive(bool active);

    /// <summary>
    /// Stops background work and an unfinished mouse action. The window calls this for all sections
    /// before it releases the first one, because releasing a 3D view can take seconds.
    /// </summary>
    void StopWork();

    /// <summary>Releases everything. The window calls this once it is certain to close.</summary>
    void Shutdown();
}
