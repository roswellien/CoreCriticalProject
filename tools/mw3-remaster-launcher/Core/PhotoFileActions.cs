using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media.Imaging;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// What the photo page does outside the launcher. Each action can be replaced, so checks never
/// touch the real Recycle Bin, clipboard or Explorer.
/// </summary>
public sealed class PhotoFileActions
{
    public Func<Window?, bool> ConfirmDelete { get; init; } = AskBeforeDelete;

    /// <summary>
    /// Returns false when the player cancelled; throws <see cref="IOException"/> on failure.
    /// </summary>
    public Func<string, Window?, bool> Recycle { get; init; } = SendToRecycleBin;

    public Action<BitmapSource> CopyImage { get; init; } = Clipboard.SetImage;
    public Action<string> ShowInFolder { get; init; } = SelectInExplorer;
    public Action<string> OpenFolder { get; init; } = OpenInExplorer;

    private static bool AskBeforeDelete(Window? owner)
    {
        const string question = "Move this photo to the Recycle Bin?";
        const string title = "Delete photo";
        const MessageBoxButton buttons = MessageBoxButton.YesNo;
        const MessageBoxImage icon = MessageBoxImage.Question;
        const MessageBoxResult defaultAnswer = MessageBoxResult.No;
        var answer = owner == null
            ? MessageBox.Show(question, title, buttons, icon, defaultAnswer)
            : MessageBox.Show(owner, question, title, buttons, icon, defaultAnswer);
        return answer == MessageBoxResult.Yes;
    }

    private static void SelectInExplorer(string path) =>
        // Explorer reads its own command line and needs the quotes exactly here.
        Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{path}\""))?.Dispose();

    private static void OpenInExplorer(string folder) =>
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{folder}\""))?.Dispose();

    private const uint DeleteOperation = 3; // FO_DELETE
    private const ushort NoConfirmation = 0x0010; // FOF_NOCONFIRMATION: the launcher already asked
    private const ushort AllowUndo = 0x0040; // FOF_ALLOWUNDO: use the Recycle Bin
    // FOF_WANTNUKEWARNING: ask when there is no Recycle Bin
    private const ushort WarnIfPermanent = 0x4000;
    private const int CancelledByPlayer = 1223; // ERROR_CANCELLED
    private const int CancelledByPlayerShell = 0x75; // DE_OPCANCELLED, the shell's own code

    // .NET's FileSystem.DeleteFile can't set WarnIfPermanent, so it could delete for good unasked.
    private static bool SendToRecycleBin(string path, Window? owner)
    {
        var operation = new ShellFileOperation
        {
            Owner = owner == null ? IntPtr.Zero : new WindowInteropHelper(owner).Handle,
            Function = DeleteOperation,
            From = path + "\0", // a list of paths: marshalling adds the second null that ends it
            Flags = AllowUndo | NoConfirmation | WarnIfPermanent
        };
        var result = SHFileOperation(ref operation);
        if (result is CancelledByPlayer or CancelledByPlayerShell) return false;
        if (result != 0)
            throw new IOException($"Windows could not delete the photo (code {result}).");
        return !operation.AnyOperationsAborted;
    }

    // SHFILEOPSTRUCTW. The launcher ships for x64 only, where the fields use natural alignment.
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct ShellFileOperation
    {
        public IntPtr Owner;
        public uint Function;
        [MarshalAs(UnmanagedType.LPWStr)] public string From;
        [MarshalAs(UnmanagedType.LPWStr)] public string? To;
        public ushort Flags;
        [MarshalAs(UnmanagedType.Bool)] public bool AnyOperationsAborted;
        public IntPtr NameMappings;
        [MarshalAs(UnmanagedType.LPWStr)] public string? ProgressTitle;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern int SHFileOperation(ref ShellFileOperation operation);
}
