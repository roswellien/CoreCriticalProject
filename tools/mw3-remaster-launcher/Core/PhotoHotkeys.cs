using System.IO;
using System.Text.Json.Serialization;

namespace MW3RemasterLauncher.Core;

public sealed record PhotoHotkeyAction(string Name, string Label);

/// <summary>
/// Ours (#781): frontend photo settings, separate from game commands. Get/Set use the runtime's
/// named rows; values store a DirectInput scan in bits 0-7 and Alt/Ctrl/Shift in bits 8-10.
/// </summary>
public sealed class PhotoHotkeys
{
    public int Photo { get; set; } = 0x57; // F11
    public int Screenshot { get; set; } = 0x43; // F9
    public static IReadOnlyList<PhotoHotkeyAction> Actions { get; } =
        [new("PHOTO", "Photo mode"), new("SCREENSHOT", "Screenshot")];

    [JsonIgnore]
    public bool IsDefault => Photo == 0x57 && Screenshot == 0x43;

    public static bool IsAction(string name) => Actions.Any(action => action.Name == name);

    public int Get(string name) => name switch
    {
        "PHOTO" => Photo,
        "SCREENSHOT" => Screenshot,
        _ => throw new ArgumentOutOfRangeException(nameof(name))
    };

    public void Set(string name, int key)
    {
        if (name == "PHOTO") Photo = key;
        else if (name == "SCREENSHOT") Screenshot = key;
        else throw new ArgumentOutOfRangeException(nameof(name));
    }

    public PhotoHotkeys Clone() => new() { Photo = Photo, Screenshot = Screenshot };

    public void Validate()
    {
        foreach (var action in Actions)
        {
            var key = Get(action.Name);
            if (key <= 0 || key > 0x7ff || (key & 255) == 0 || ControlKeys.IsReservedScan(key & 255))
                throw new InvalidDataException("Invalid photo key. Choose a key other than F10.");
        }
        if (Photo == Screenshot)
            throw new InvalidDataException("Photo mode and screenshot keys must differ.");
    }

    // Match InputBindingConfig: an extra regular key or mouse button does not stop a hotkey firing.
    public static bool ComboUses(ControlCombo combo, int key)
    {
        var scan = key & 255;
        var hasScan = false;
        var modifiers = 0;
        foreach (var input in combo.Inputs)
        {
            if (input.Kind != ControlComboInputKind.Key) continue;
            if (input.Code == scan) hasScan = true;
            else modifiers |= input.Code switch
            {
                0x38 or 0xb8 => 1,
                0x1d or 0x9d => 2,
                0x2a or 0x36 => 4,
                _ => 0
            };
        }
        return hasScan && modifiers == ((key >> 8) & 7);
    }
}
