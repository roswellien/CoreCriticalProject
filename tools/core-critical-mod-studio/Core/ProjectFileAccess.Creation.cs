using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

internal static partial class ProjectFileAccess
{
    private const uint FILE_DIRECTORY_FILE = 0x00000001;
    private const uint FILE_OPEN_IF = 3;
    private const int FileDirectoryInformation = 1;
    private const int STATUS_NO_MORE_FILES = unchecked((int)0x80000006);
    private const int STATUS_NO_SUCH_FILE = unchecked((int)0xC000000F);

    internal readonly record struct DirectoryEntry(string Name, bool IsDirectory, bool IsReparsePoint);

    internal sealed class PinnedDirectoryPrefix(
        PinnedDirectory existingAncestor,
        IReadOnlyList<string> missingSegments) : IDisposable
    {
        public PinnedDirectory ExistingAncestor { get; } = existingAncestor;
        public IReadOnlyList<string> MissingSegments { get; } = missingSegments;
        public bool TargetExists => MissingSegments.Count == 0;
        public void Dispose() => ExistingAncestor.Dispose();
    }

    public static PinnedDirectoryPrefix PinExistingPrefix(
        string directoryPath, FileAccessHooks? hooks = null)
    {
        PackLibrary.RequireOrdinaryPath(directoryPath);
        var fullPath = Path.TrimEndingDirectorySeparator(Path.GetFullPath(directoryPath));
        PackLibrary.RequireOrdinaryPath(fullPath);

        var root = Path.GetPathRoot(fullPath);
        if (string.IsNullOrEmpty(root))
            throw new IOException($"Cannot resolve root directory for '{fullPath}'.");

        var handles = new List<SafeFileHandle>();
        try
        {
            var currentHandle = OpenRootDirectory(root, fullPath);
            handles.Add(currentHandle);
            var currentPath = root;
            var remainder = fullPath.Length > root.Length ? fullPath.Substring(root.Length) : string.Empty;
            var segments = remainder.Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries);
            var missing = new List<string>();

            for (int i = 0; i < segments.Length; i++)
            {
                var segment = segments[i];
                ValidateLeafName(segment);
                var nextPath = Path.Combine(currentPath, segment);
                var child = OpenRelativeHandle(
                    currentHandle, segment,
                    FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                    out int status);

                if (status is STATUS_OBJECT_NAME_NOT_FOUND or STATUS_OBJECT_PATH_NOT_FOUND)
                {
                    for (int j = i; j < segments.Length; j++)
                    {
                        ValidateLeafName(segments[j]);
                        missing.Add(segments[j]);
                    }
                    break;
                }
                if (status < 0 || child is null)
                    throw ExceptionFromNtStatus(status, nextPath, isDirectory: true);

                handles.Add(child);
                uint attrs = GetAttributesByHandle(child, nextPath);
                if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                    throw new IOException($"Refused linked path '{nextPath}'.");
                if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
                    throw new IOException($"Expected a directory at '{nextPath}'.");
                currentPath = nextPath;
                currentHandle = child;
            }

            return new PinnedDirectoryPrefix(FinishPin(currentPath, handles, hooks), missing);
        }
        catch
        {
            DisposeHandles(handles);
            throw;
        }
    }

    public static PinnedDirectory CreateAndPinRelativeDirectory(
        PinnedDirectory parent,
        IReadOnlyList<string> relativeSegments,
        bool allowExistingIntermediate,
        bool allowExistingLeaf,
        FileAccessHooks? hooks = null)
    {
        if (relativeSegments.Count == 0)
            throw new ArgumentException("At least one relative directory segment is required.", nameof(relativeSegments));

        var handles = new List<SafeFileHandle>();
        var currentHandle = parent.Handle;
        var currentPath = parent.FullPath;
        try
        {
            for (int i = 0; i < relativeSegments.Count; i++)
            {
                var segment = relativeSegments[i];
                ValidateLeafName(segment);
                currentPath = Path.Combine(currentPath, segment);
                bool allowExisting = i < relativeSegments.Count - 1
                    ? allowExistingIntermediate
                    : allowExistingLeaf;
                var child = OpenRelativeHandle(
                    currentHandle, segment,
                    FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    allowExisting ? FILE_OPEN_IF : FILE_CREATE,
                    FILE_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                    out int status,
                    FILE_ATTRIBUTE_DIRECTORY);

                if (status == STATUS_OBJECT_NAME_COLLISION)
                    throw new IOException($"Directory '{currentPath}' already exists or changed on disk.");
                if (status < 0 || child is null)
                    throw ExceptionFromNtStatus(status, currentPath, isDirectory: true);

                handles.Add(child);
                uint attrs = GetAttributesByHandle(child, currentPath);
                if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                    throw new IOException($"Refused linked path '{currentPath}'.");
                if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
                    throw new IOException($"Expected a directory at '{currentPath}'.");
                currentHandle = child;
            }

            return FinishPin(currentPath, handles, hooks);
        }
        catch
        {
            DisposeHandles(handles);
            throw;
        }
    }

    public static bool IsDirectoryEmpty(PinnedDirectory pinnedDirectory) =>
        EnumerateDirectory(pinnedDirectory, stopAfterFirst: true).Count == 0;

    public static List<DirectoryEntry> EnumerateDirectory(
        PinnedDirectory pinnedDirectory, bool stopAfterFirst = false)
    {
        const int bufferSize = 65536;
        var entries = new List<DirectoryEntry>();
        IntPtr buffer = Marshal.AllocHGlobal(bufferSize);
        try
        {
            bool restartScan = true;
            while (true)
            {
                int status = NtQueryDirectoryFile(
                    pinnedDirectory.Handle, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero,
                    out _, buffer, (uint)bufferSize, FileDirectoryInformation,
                    returnSingleEntry: false, IntPtr.Zero, restartScan);
                restartScan = false;

                if (status is STATUS_NO_MORE_FILES or STATUS_NO_SUCH_FILE)
                    break;
                if (status < 0)
                    throw ExceptionFromNtStatus(status, pinnedDirectory.FullPath, isDirectory: true);

                int offset = 0;
                while (true)
                {
                    IntPtr entryPtr = IntPtr.Add(buffer, offset);
                    int nextEntryOffset = Marshal.ReadInt32(entryPtr, 0);
                    uint attrs = unchecked((uint)Marshal.ReadInt32(entryPtr, 56));
                    int nameByteLength = Marshal.ReadInt32(entryPtr, 60);
                    if (nameByteLength < 0 || (nameByteLength & 1) != 0
                        || offset + 64 + nameByteLength > bufferSize)
                        throw new IOException($"Invalid directory entry in '{pinnedDirectory.FullPath}'.");

                    string name = Marshal.PtrToStringUni(IntPtr.Add(entryPtr, 64), nameByteLength / 2);
                    if (name is not ("." or ".."))
                    {
                        entries.Add(new DirectoryEntry(
                            name,
                            IsDirectory: (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0,
                            IsReparsePoint: (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0));
                        if (stopAfterFirst)
                            return entries;
                    }
                    if (nextEntryOffset == 0)
                        break;
                    offset += nextEntryOffset;
                }
            }
            return entries;
        }
        finally
        {
            Marshal.FreeHGlobal(buffer);
        }
    }

    [DllImport("ntdll.dll")]
    private static extern int NtQueryDirectoryFile(
        SafeFileHandle fileHandle,
        IntPtr eventHandle,
        IntPtr apcRoutine,
        IntPtr apcContext,
        out IO_STATUS_BLOCK ioStatusBlock,
        IntPtr fileInformation,
        uint length,
        int fileInformationClass,
        [MarshalAs(UnmanagedType.U1)] bool returnSingleEntry,
        IntPtr fileName,
        [MarshalAs(UnmanagedType.U1)] bool restartScan);
}
