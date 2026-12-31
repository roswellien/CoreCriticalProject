namespace MW3RemasterLauncher.Core;

/// <summary>
/// The photo mode and screenshot keys the next game will really use. They differ from the saved
/// keys when that game can't be given custom ones; <see cref="Note"/> then says why.
/// </summary>
public sealed record PhotoKeyGuide(string PhotoModeKey, string ScreenshotKey, string Note)
{
    /// <summary>
    /// Works out the keys from the player's files. It can hash the whole runtime, so call it off
    /// the UI thread.
    /// </summary>
    public static PhotoKeyGuide Read(LauncherSettings settings, string basePath, string dataRoot)
    {
        var saved = ReadSavedKeys(dataRoot);
        var modularProfileSelected = !string.IsNullOrWhiteSpace(settings.ModularContentProfile);
        // Default keys work with every runtime, so only custom keys need the slow runtime check.
        var runtimeReadsPhotoKeys = !saved.IsDefault && !modularProfileSelected &&
            NativeGameRunner.TryReadSelectedContract(basePath, dataRoot)
                ?.SupportsPhotoHotkeys == true;
        return Resolve(saved, modularProfileSelected, runtimeReadsPhotoKeys);
    }

    public static PhotoKeyGuide Resolve(PhotoHotkeys saved, bool modularProfileSelected,
        bool runtimeReadsPhotoKeys)
    {
        // ModProfiles.LaunchInfo gives the game no key file, so it keeps its own defaults.
        var customKeysReachTheGame = runtimeReadsPhotoKeys && !modularProfileSelected;
        if (saved.IsDefault || customKeysReachTheGame) return Create(saved, note: "");

        var note = modularProfileSelected
            ? "Your custom photo keys aren't used with a modular content profile, " +
                "so the game uses its defaults."
            : "Your custom photo keys need a newer MW3-RE runtime, so the game uses its defaults.";
        return Create(new PhotoHotkeys(), note);
    }

    private static PhotoKeyGuide Create(PhotoHotkeys keys, string note) =>
        new(ControlKeys.Label(keys.Photo), ControlKeys.Label(keys.Screenshot), note);

    private static PhotoHotkeys ReadSavedKeys(string dataRoot)
    {
        try
        {
            return NativeControls.LoadSelectedProfile(dataRoot)?.PhotoHotkeys ?? new PhotoHotkeys();
        }
        catch (Exception)
        {
            return new PhotoHotkeys(); // the Controls window reports a damaged controls file
        }
    }
}
