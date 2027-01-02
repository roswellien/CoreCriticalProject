using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Windows handle-based file and directory access for Mod Studio project documents.
/// Pins parent directory components with no-follow handles (disallowing rename/delete while held),
/// opens leaf files relative to the pinned parent without following reparse points, publishes new
/// files via CREATE_NEW temp handles and no-overwrite handle-based rename, and updates existing
/// files atomically via local NTFS transactions (TxF).
/// </summary>
internal static partial class ProjectFileAccess
{
    private const uint FILE_READ_DATA = 0x00000001, FILE_WRITE_DATA = 0x00000002;
    private const uint FILE_READ_ATTRIBUTES = 0x00000080, FILE_WRITE_ATTRIBUTES = 0x00000100;
    private const uint DELETE = 0x00010000, SYNCHRONIZE = 0x00100000;
    private const uint FILE_SHARE_READ = 0x00000001, FILE_SHARE_WRITE = 0x00000002, FILE_SHARE_DELETE = 0x00000004;
    private const uint OPEN_EXISTING = 3, FILE_OPEN = 1, FILE_CREATE = 2;
    private const uint FILE_FLAG_BACKUP_SEMANTICS = 0x02000000, FILE_FLAG_OPEN_REPARSE_POINT = 0x00200000;
    private const uint FILE_SYNCHRONOUS_IO_NONALERT = 0x00000020, FILE_NON_DIRECTORY_FILE = 0x00000040;
    private const uint FILE_OPEN_REPARSE_POINT = 0x00200000;
    private const uint FILE_ATTRIBUTE_READONLY = 0x00000001, FILE_ATTRIBUTE_DIRECTORY = 0x00000010;
    private const uint FILE_ATTRIBUTE_NORMAL = 0x00000080, FILE_ATTRIBUTE_REPARSE_POINT = 0x00000400;
    private const uint OBJ_CASE_INSENSITIVE = 0x00000040;
    private const uint FILE_BEGIN = 0, FILE_NAME_NORMALIZED = 0x0, VOLUME_NAME_NT = 0x2;
    private const int FileRenameInformation = 10, FileDispositionInformation = 13;

    private const int ERROR_INVALID_FUNCTION = 1, ERROR_FILE_NOT_FOUND = 2, ERROR_PATH_NOT_FOUND = 3;
    private const int ERROR_ACCESS_DENIED = 5, ERROR_WRITE_PROTECT = 19;
    private const int ERROR_SHARING_VIOLATION = 32, ERROR_LOCK_VIOLATION = 33;
    private const int ERROR_NOT_SUPPORTED = 50, ERROR_CALL_NOT_IMPLEMENTED = 120;
    private const int ERROR_TRANSACTIONAL_CONFLICT = 6800, ERROR_RM_NOT_ACTIVE = 6801;
    private const int ERROR_TRANSACTIONS_UNSUPPORTED_REMOTE = 6806;
    private const int ERROR_EFS_NOT_ALLOWED_IN_TRANSACTION = 6831, ERROR_TRANSACTIONAL_OPEN_NOT_ALLOWED = 6832;

    private const int STATUS_ACCESS_DENIED = unchecked((int)0xC0000022);
    private const int STATUS_OBJECT_NAME_NOT_FOUND = unchecked((int)0xC0000034);
    private const int STATUS_OBJECT_NAME_COLLISION = unchecked((int)0xC0000035);
    private const int STATUS_OBJECT_PATH_NOT_FOUND = unchecked((int)0xC000003A);
    private const int STATUS_SHARING_VIOLATION = unchecked((int)0xC0000043);
    private const int STATUS_MEDIA_WRITE_PROTECTED = unchecked((int)0xC00000A2);
    private const int STATUS_FILE_IS_A_DIRECTORY = unchecked((int)0xC00000BA);
    private const int STATUS_NOT_A_DIRECTORY = unchecked((int)0xC0000103);
    private static readonly char[] InvalidLeafChars = ['\\', '/', '\0'];

    internal sealed class FileAccessHooks
    {
        public Action<string>? OnDirectoryPinned { get; set; }
        public Action<string>? BeforeLeafOpen { get; set; }
        public Action<string, string>? AfterTempWriteBeforePublish { get; set; }
        public Action? BeforeTransactionCommit { get; set; }
    }

    internal sealed class PinnedDirectory(string fullPath, List<SafeFileHandle> handles) : IDisposable
    {
        private bool disposed;
        public string FullPath { get; } = fullPath;
        public SafeFileHandle Handle => handles[^1];

        public void Dispose()
        {
            if (disposed) return;
            disposed = true;
            DisposeHandles(handles);
        }
    }

    public static PinnedDirectory PinDirectory(string directoryPath, FileAccessHooks? hooks = null)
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
            handles.Add(OpenRootDirectory(root, fullPath));
            var remainder = fullPath.Length > root.Length ? fullPath.Substring(root.Length) : string.Empty;
            var segments = remainder.Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries);
            PinRelativeSegments(
                handles[^1], root, segments, allowMissing: false,
                leafNotDirAsMissing: true, fullPath, handles);
            return FinishPin(fullPath, handles, hooks);
        }
        catch
        {
            DisposeHandles(handles);
            throw;
        }
    }

    public static PinnedDirectory? TryPinSubdirectory(
        PinnedDirectory parent,
        IReadOnlyList<string> relativeSegments,
        bool allowMissing,
        FileAccessHooks? hooks = null)
    {
        var handles = new List<SafeFileHandle>();
        try
        {
            var currentPath = PinRelativeSegments(
                parent.Handle, parent.FullPath, relativeSegments, allowMissing,
                leafNotDirAsMissing: false, parent.FullPath, handles);
            if (currentPath is null)
            {
                DisposeHandles(handles);
                return null;
            }
            return FinishPin(currentPath, handles, hooks);
        }
        catch
        {
            DisposeHandles(handles);
            throw;
        }
    }

    public static SafeFileHandle? TryOpenRegularFileForRead(
        PinnedDirectory parent,
        string leafName,
        string displayName,
        FileAccessHooks? hooks = null)
    {
        ValidateLeafName(leafName);
        var fullPath = Path.Combine(parent.FullPath, leafName);
        hooks?.BeforeLeafOpen?.Invoke(fullPath);

        var handle = OpenRelativeHandle(
            parent.Handle, leafName,
            FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
            out int status);

        if (status == STATUS_OBJECT_NAME_NOT_FOUND) return null;
        if (status < 0 || handle is null)
            throw ExceptionFromNtStatus(status, fullPath, isDirectory: false);

        try
        {
            uint attrs = GetAttributesByHandle(handle, fullPath);
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                throw new IOException($"Refused linked path '{fullPath}'.");
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
                throw new InvalidDataException($"Expected a JSON file at '{displayName}', but found a directory.");
            return handle;
        }
        catch
        {
            handle.Dispose();
            throw;
        }
    }

    public static byte[]? TryReadAllBytesUnlinked(
        string path, string displayName, bool allowMissingParent = false, FileAccessHooks? hooks = null)
    {
        PackLibrary.RequireOrdinaryPath(path);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);
        var parentPath = Path.GetDirectoryName(fullPath)
            ?? throw new IOException($"Cannot determine parent directory for '{fullPath}'.");

        PinnedDirectory pinnedParent;
        try { pinnedParent = PinDirectory(parentPath, hooks); }
        catch (DirectoryNotFoundException) when (allowMissingParent) { return null; }

        using (pinnedParent)
        using (var handle = TryOpenRegularFileForRead(pinnedParent, Path.GetFileName(fullPath), displayName, hooks))
            return handle is null ? null : ReadAllBytes(handle);
    }

    public static byte[] ReadAllBytesUnlinked(string path, string displayName, FileAccessHooks? hooks = null) =>
        TryReadAllBytesUnlinked(path, displayName, allowMissingParent: false, hooks)
            ?? throw new FileNotFoundException($"Could not find file '{Path.GetFullPath(path)}'.", path);

    public static byte[] ReadAllBytes(SafeFileHandle handle)
    {
        using var output = new MemoryStream();
        var buffer = new byte[16384];
        while (true)
        {
            if (!ReadFile(handle, buffer, (uint)buffer.Length, out uint bytesRead, IntPtr.Zero))
                throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
            if (bytesRead == 0) break;
            output.Write(buffer, 0, (int)bytesRead);
        }
        return output.ToArray();
    }

    public static void WriteAtomically(
        string path, byte[] content, Func<byte[], bool>? expectedContentMatcher,
        bool expectExisting, FileAccessHooks? hooks = null)
    {
        PackLibrary.RequireOrdinaryPath(path);
        var fullPath = Path.GetFullPath(path);
        PackLibrary.RequireOrdinaryPath(fullPath);
        var parentPath = Path.GetDirectoryName(fullPath)
            ?? throw new IOException($"Cannot determine parent directory for '{fullPath}'.");
        using var pinnedParent = PinDirectory(parentPath, hooks);
        WriteAtomicallyInPinnedDirectory(
            pinnedParent, Path.GetFileName(fullPath), content, expectedContentMatcher, expectExisting, hooks);
    }

    public static void WriteAtomicallyInPinnedDirectory(
        PinnedDirectory pinnedParent, string leafName, byte[] content,
        Func<byte[], bool>? expectedContentMatcher, bool expectExisting,
        FileAccessHooks? hooks = null)
    {
        ValidateLeafName(leafName);
        var fullPath = Path.Combine(pinnedParent.FullPath, leafName);
        var (tempHandle, tempFullPath) = CreateTemporaryFile(pinnedParent, leafName);
        bool tempPublishedAsTarget = false;
        try
        {
            WriteAllBytes(tempHandle, content);
            if (!FlushFileBuffers(tempHandle))
                throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);

            hooks?.AfterTempWriteBeforePublish?.Invoke(fullPath, tempFullPath);

            if (expectExisting)
            {
                PublishExistingFileTransacted(pinnedParent, leafName, fullPath, content, expectedContentMatcher);
            }
            else
            {
                int renameStatus = RenameByHandleNoOverwrite(tempHandle, pinnedParent.Handle, leafName);
                if (renameStatus == STATUS_OBJECT_NAME_COLLISION)
                    throw new IOException($"{fullPath} changed on disk. Reopen the project before saving.");
                if (renameStatus < 0)
                    throw ExceptionFromNtStatus(renameStatus, fullPath, isDirectory: false);
                tempPublishedAsTarget = true;
            }
        }
        finally
        {
            if (!tempPublishedAsTarget) TryMarkDeleteByHandle(tempHandle);
            tempHandle.Dispose();
        }
    }

    // The lock is opened without sharing and removed on close, including failed creation.
    // Opening relative to a pinned parent avoids following a substituted lock-file link.
    internal static SafeFileHandle AcquireWriterLock(PinnedDirectory folder) =>
        AcquireLock(folder, ".studio-write.lock");

    /// <summary>
    /// Keeps every other Studio window from fitting in this project until the handle is closed.
    /// Saving stays possible: a fit takes minutes, and it saves its own choices on the way.
    /// </summary>
    internal static SafeFileHandle AcquireFitLock(string projectFolder)
    {
        using var folder = PinDirectory(projectFolder);
        return AcquireLock(folder, ".studio-fit.lock", inUse:
            "Another Mod Studio window is already fitting a mech in this project. "
            + "Wait until it has finished or cancel it there, then open this project again.");
    }

    private static SafeFileHandle AcquireLock(
        PinnedDirectory folder, string leaf, string? inUse = null)
    {
        var handle = OpenRelativeHandle(folder.Handle, leaf,
            FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | DELETE | SYNCHRONIZE,
            0, FILE_OPEN_IF, FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT
                | FILE_SYNCHRONOUS_IO_NONALERT | 0x00001000 /* FILE_DELETE_ON_CLOSE */,
            out int status, FILE_ATTRIBUTE_NORMAL);
        if (status == STATUS_SHARING_VIOLATION && inUse is not null) throw new IOException(inUse);
        if (status < 0 || handle is null)
            throw ExceptionFromNtStatus(status, Path.Combine(folder.FullPath, leaf), false);
        try
        {
            VerifyTransactedTargetHandle(folder, leaf, Path.Combine(folder.FullPath, leaf), handle);
            return handle;
        }
        catch { handle.Dispose(); throw; }
    }

    internal sealed record DocumentWrite(
        string Name, byte[] Bytes, JsonFieldWriter? Expected, bool Write = true);

    // Pending metadata must become visible together. A TxF failure leaves every previous
    // document intact; unsupported filesystems fail visibly instead of using partial writes.
    internal static void WritePendingTransaction(
        PinnedDirectory folder, IReadOnlyList<DocumentWrite> writes, FileAccessHooks? hooks = null)
    {
        using var transaction = CreateTransaction(
            IntPtr.Zero, IntPtr.Zero, 0, 0, 0, 0, "CoreCriticalModStudio pending project");
        if (transaction.IsInvalid)
            throw ExceptionFromTxFError(Marshal.GetLastWin32Error(), folder.FullPath);
        bool committed = false;
        var parents = new List<PinnedDirectory>();
        var handles = new List<SafeFileHandle>();
        try
        {
            foreach (var write in writes)
            {
                var segments = write.Name.Split(Path.DirectorySeparatorChar);
                foreach (var segment in segments) ValidateLeafName(segment);
                var parent = folder;
                if (segments.Length > 1)
                {
                    parent = TryPinSubdirectory(folder, segments[..^1], allowMissing: false, hooks)!;
                    parents.Add(parent);
                }
                string leaf = segments[^1];
                var fullPath = Path.Combine(parent.FullPath, leaf);
                hooks?.BeforeLeafOpen?.Invoke(fullPath);
                var handle = CreateFileTransactedW(fullPath,
                    FILE_READ_DATA | (write.Write ? FILE_WRITE_DATA : 0) | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                    FILE_SHARE_READ, IntPtr.Zero,
                    write.Expected is null ? 1u : OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
                    IntPtr.Zero, transaction, IntPtr.Zero, IntPtr.Zero);
                // Read-only TxF opens do not retain conflict protection after close.
                // Keep every verified no-write-sharing handle alive through the commit.
                handles.Add(handle);
                if (handle.IsInvalid)
                    throw ExceptionFromTxFError(Marshal.GetLastWin32Error(), fullPath);
                VerifyTransactedTargetHandle(parent, leaf, fullPath, handle, write.Write);
                if (write.Expected is not null && !write.Expected.Matches(ReadAllBytes(handle)))
                    throw new IOException($"{fullPath} changed on disk. Reopen the project before saving.");
                if (!write.Write) continue;
                if (!SetFilePointerEx(handle, 0, out _, FILE_BEGIN) || !SetEndOfFile(handle))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
                WriteAllBytes(handle, write.Bytes);
                if (!FlushFileBuffers(handle))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
            }
            hooks?.BeforeTransactionCommit?.Invoke();
            if (!CommitTransaction(transaction))
                throw ExceptionFromTxFError(Marshal.GetLastWin32Error(), folder.FullPath);
            committed = true;
        }
        finally
        {
            if (!committed) RollbackTransaction(transaction);
            foreach (var handle in handles) handle.Dispose();
            foreach (var parent in parents) parent.Dispose();
        }
    }

    private static void PublishExistingFileTransacted(
        PinnedDirectory pinnedParent, string leafName, string fullPath, byte[] content,
        Func<byte[], bool>? expectedContentMatcher)
    {
        using var transaction = CreateTransaction(
            IntPtr.Zero, IntPtr.Zero, 0, 0, 0, 0, "CoreCriticalModStudio save");
        if (transaction.IsInvalid)
            throw ExceptionFromTxFError(Marshal.GetLastWin32Error(), fullPath);

        bool committed = false;
        try
        {
            using (var targetHandle = OpenExistingFileTransacted(fullPath, transaction))
            {
                VerifyTransactedTargetHandle(pinnedParent, leafName, fullPath, targetHandle);

                if (expectedContentMatcher is not null && !expectedContentMatcher(ReadAllBytes(targetHandle)))
                    throw new IOException($"{fullPath} changed on disk. Reopen the project before saving.");

                if (!SetFilePointerEx(targetHandle, 0, out _, FILE_BEGIN))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
                if (!SetEndOfFile(targetHandle))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);

                WriteAllBytes(targetHandle, content);
                if (!FlushFileBuffers(targetHandle))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
            }

            if (!CommitTransaction(transaction))
                throw ExceptionFromTxFError(Marshal.GetLastWin32Error(), fullPath);
            committed = true;
        }
        finally
        {
            if (!committed)
                RollbackTransaction(transaction);
        }
    }

    private static SafeFileHandle OpenExistingFileTransacted(string fullPath, SafeFileHandle transaction)
    {
        var handle = CreateFileTransactedW(
            fullPath,
            FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
            FILE_SHARE_READ,
            IntPtr.Zero,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
            IntPtr.Zero,
            transaction,
            IntPtr.Zero,
            IntPtr.Zero);

        if (!handle.IsInvalid)
            return handle;

        int error = Marshal.GetLastWin32Error();
        handle.Dispose();
        if (error is ERROR_FILE_NOT_FOUND or ERROR_PATH_NOT_FOUND)
            throw new IOException($"{fullPath} changed on disk. Reopen the project before saving.");
        throw ExceptionFromTxFError(error, fullPath);
    }

    private static void VerifyTransactedTargetHandle(
        PinnedDirectory pinnedParent, string leafName, string fullPath, SafeFileHandle targetHandle,
        bool requireWritable = true)
    {
        var targetInfo = GetFileInfoByHandle(targetHandle, fullPath);
        if ((targetInfo.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            throw new IOException($"Refused linked path '{fullPath}'.");
        if ((targetInfo.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            throw new InvalidDataException($"Expected a JSON file at '{fullPath}', not a directory.");
        if (requireWritable && (targetInfo.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0)
            throw new UnauthorizedAccessException($"Access to the path '{fullPath}' is denied.");
        if (targetInfo.NumberOfLinks != 1)
            throw new IOException($"Refused hard-linked or unlinked path '{fullPath}'.");

        var parentInfo = GetFileInfoByHandle(pinnedParent.Handle, pinnedParent.FullPath);
        if (targetInfo.VolumeSerialNumber != parentInfo.VolumeSerialNumber)
            throw new IOException($"Refused redirected path '{fullPath}'.");

        var parentFinalPath = GetFinalPathByHandle(pinnedParent.Handle, pinnedParent.FullPath);
        var targetFinalPath = GetFinalPathByHandle(targetHandle, fullPath);
        var expectedFinalPath = parentFinalPath.TrimEnd('\\') + "\\" + leafName;
        if (!string.Equals(targetFinalPath, expectedFinalPath, StringComparison.OrdinalIgnoreCase))
            throw new IOException($"Refused redirected path '{fullPath}'.");
    }

    private static string? PinRelativeSegments(
        SafeFileHandle currentHandle, string currentPath, IReadOnlyList<string> segments,
        bool allowMissing, bool leafNotDirAsMissing, string fullTargetPath, List<SafeFileHandle> handles)
    {
        for (int i = 0; i < segments.Count; i++)
        {
            var segment = segments[i];
            ValidateLeafName(segment);
            currentPath = Path.Combine(currentPath, segment);
            var child = OpenRelativeHandle(
                currentHandle, segment,
                // Directory list access makes the no-delete sharing mode enforceable.
                FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                FILE_OPEN, FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                out int status);

            if (status is STATUS_OBJECT_NAME_NOT_FOUND or STATUS_OBJECT_PATH_NOT_FOUND)
            {
                if (allowMissing) return null;
                throw new DirectoryNotFoundException($"Project folder '{fullTargetPath}' does not exist.");
            }
            if (status < 0 || child is null)
                throw ExceptionFromNtStatus(status, currentPath, isDirectory: true);

            handles.Add(child);
            uint attrs = GetAttributesByHandle(child, currentPath);
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                throw new IOException($"Refused linked path '{currentPath}'.");
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
            {
                if (leafNotDirAsMissing && i == segments.Count - 1)
                    throw new DirectoryNotFoundException($"Project folder '{fullTargetPath}' does not exist.");
                throw new InvalidDataException($"Expected a directory at '{currentPath}'.");
            }
            currentHandle = child;
        }
        return currentPath;
    }

    private static PinnedDirectory FinishPin(
        string fullPath, List<SafeFileHandle> handles, FileAccessHooks? hooks)
    {
        var pinned = new PinnedDirectory(fullPath, handles);
        try { hooks?.OnDirectoryPinned?.Invoke(fullPath); }
        catch { pinned.Dispose(); throw; }
        return pinned;
    }

    private static (SafeFileHandle Handle, string FullPath) CreateTemporaryFile(
        PinnedDirectory pinnedParent, string leafName)
    {
        for (int attempt = 0; attempt < 4; attempt++)
        {
            var tempName = leafName + "." + Guid.NewGuid().ToString("N") + ".tmp";
            var handle = OpenRelativeHandle(
                pinnedParent.Handle, tempName,
                FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES | DELETE | SYNCHRONIZE,
                shareAccess: 0, FILE_CREATE,
                FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                out int status, FILE_ATTRIBUTE_NORMAL);

            if (status >= 0 && handle is not null)
                return (handle, Path.Combine(pinnedParent.FullPath, tempName));
            if (status != STATUS_OBJECT_NAME_COLLISION)
                throw ExceptionFromNtStatus(status, Path.Combine(pinnedParent.FullPath, tempName), isDirectory: false);
        }
        throw new IOException($"Could not create a unique temporary file in '{pinnedParent.FullPath}'.");
    }

    private static SafeFileHandle OpenRootDirectory(string rootPath, string fullPath)
    {
        var handle = CreateFileW(
            rootPath, FILE_READ_ATTRIBUTES | SYNCHRONIZE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            IntPtr.Zero, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, IntPtr.Zero);

        if (handle.IsInvalid)
        {
            int error = Marshal.GetLastWin32Error();
            handle.Dispose();
            throw error switch
            {
                2 or 3 or 21 => new DirectoryNotFoundException($"Project folder '{fullPath}' does not exist."),
                5 => new UnauthorizedAccessException($"Access to the path '{rootPath}' is denied."),
                _ => new IOException(new Win32Exception(error).Message)
            };
        }

        try
        {
            uint attrs = GetAttributesByHandle(handle, rootPath);
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                throw new IOException($"Refused linked path '{rootPath}'.");
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
                throw new DirectoryNotFoundException($"Project folder '{fullPath}' does not exist.");
            return handle;
        }
        catch { handle.Dispose(); throw; }
    }

    private static SafeFileHandle? OpenRelativeHandle(
        SafeFileHandle parentDirectory, string relativeName, uint desiredAccess, uint shareAccess,
        uint createDisposition, uint createOptions, out int status, uint fileAttributes = 0)
    {
        IntPtr nameBuffer = Marshal.StringToHGlobalUni(relativeName);
        IntPtr unicodePtr = Marshal.AllocHGlobal(Marshal.SizeOf<UNICODE_STRING>());
        bool addedRef = false;
        try
        {
            int byteLen = checked(relativeName.Length * 2);
            Marshal.StructureToPtr(new UNICODE_STRING
            {
                Length = checked((ushort)byteLen),
                MaximumLength = checked((ushort)(byteLen + 2)),
                Buffer = nameBuffer
            }, unicodePtr, fDeleteOld: false);

            parentDirectory.DangerousAddRef(ref addedRef);
            var oa = new OBJECT_ATTRIBUTES
            {
                Length = Marshal.SizeOf<OBJECT_ATTRIBUTES>(),
                RootDirectory = parentDirectory.DangerousGetHandle(),
                ObjectName = unicodePtr,
                Attributes = OBJ_CASE_INSENSITIVE
            };

            status = NtCreateFile(
                out IntPtr rawHandle, desiredAccess, ref oa, out _, IntPtr.Zero,
                fileAttributes, shareAccess, createDisposition, createOptions, IntPtr.Zero, 0);
            return status >= 0 ? new SafeFileHandle(rawHandle, ownsHandle: true) : null;
        }
        finally
        {
            if (addedRef) parentDirectory.DangerousRelease();
            Marshal.FreeHGlobal(unicodePtr);
            Marshal.FreeHGlobal(nameBuffer);
        }
    }

    private static int RenameByHandleNoOverwrite(
        SafeFileHandle sourceHandle, SafeFileHandle targetDirectory, string targetLeafName)
    {
        byte[] nameBytes = Encoding.Unicode.GetBytes(targetLeafName);
        int ptrSize = IntPtr.Size;
        int headerSize = ptrSize * 2 + 4;
        int bufferSize = Math.Max(headerSize + nameBytes.Length, ptrSize == 8 ? 24 : 16);
        IntPtr buffer = Marshal.AllocHGlobal(bufferSize);
        bool addedRef = false;
        try
        {
            for (int i = 0; i < bufferSize; i++) Marshal.WriteByte(buffer, i, 0);
            targetDirectory.DangerousAddRef(ref addedRef);
            Marshal.WriteIntPtr(buffer, ptrSize, targetDirectory.DangerousGetHandle());
            Marshal.WriteInt32(buffer, ptrSize * 2, nameBytes.Length);
            Marshal.Copy(nameBytes, 0, IntPtr.Add(buffer, headerSize), nameBytes.Length);

            return NtSetInformationFile(
                sourceHandle, out _, buffer, (uint)bufferSize, FileRenameInformation);
        }
        finally
        {
            if (addedRef) targetDirectory.DangerousRelease();
            Marshal.FreeHGlobal(buffer);
        }
    }

    private static void TryMarkDeleteByHandle(SafeFileHandle handle)
    {
        IntPtr buffer = Marshal.AllocHGlobal(1);
        try
        {
            Marshal.WriteByte(buffer, 0, 1);
            NtSetInformationFile(handle, out _, buffer, 1, FileDispositionInformation);
        }
        finally { Marshal.FreeHGlobal(buffer); }
    }

    private static void WriteAllBytes(SafeFileHandle handle, byte[] content)
    {
        if (content.Length == 0) return;
        var pinned = GCHandle.Alloc(content, GCHandleType.Pinned);
        try
        {
            IntPtr basePtr = pinned.AddrOfPinnedObject();
            int offset = 0;
            while (offset < content.Length)
            {
                if (!WriteFile(handle, IntPtr.Add(basePtr, offset), (uint)(content.Length - offset), out uint written, IntPtr.Zero))
                    throw new IOException(new Win32Exception(Marshal.GetLastWin32Error()).Message);
                if (written == 0) throw new IOException("Short write while writing file.");
                offset += (int)written;
            }
        }
        finally { pinned.Free(); }
    }

    private static BY_HANDLE_FILE_INFORMATION GetFileInfoByHandle(SafeFileHandle handle, string path)
    {
        if (!GetFileInformationByHandle(handle, out var info))
            throw new IOException($"Could not inspect handle for '{path}': {new Win32Exception(Marshal.GetLastWin32Error()).Message}");
        return info;
    }

    private static uint GetAttributesByHandle(SafeFileHandle handle, string path) =>
        GetFileInfoByHandle(handle, path).FileAttributes;

    private static string GetFinalPathByHandle(SafeFileHandle handle, string path)
    {
        uint capacity = 260;
        while (true)
        {
            var buffer = new char[capacity];
            uint length = GetFinalPathNameByHandleW(handle, buffer, capacity, FILE_NAME_NORMALIZED | VOLUME_NAME_NT);
            if (length == 0)
                throw new IOException($"Could not resolve final path for '{path}': {new Win32Exception(Marshal.GetLastWin32Error()).Message}");
            if (length < capacity)
                return new string(buffer, 0, (int)length);
            capacity = length + 1;
        }
    }

    private static Exception ExceptionFromTxFError(int error, string path) => error switch
    {
        ERROR_ACCESS_DENIED or ERROR_WRITE_PROTECT =>
            new UnauthorizedAccessException($"Access to the path '{path}' is denied."),
        ERROR_SHARING_VIOLATION or ERROR_LOCK_VIOLATION =>
            new IOException($"The process cannot access '{path}' because it is being used by another process."),
        ERROR_TRANSACTIONAL_CONFLICT =>
            new IOException($"Cannot atomically save '{path}' because another transaction is modifying it."),
        ERROR_INVALID_FUNCTION or ERROR_NOT_SUPPORTED or ERROR_CALL_NOT_IMPLEMENTED or
        ERROR_RM_NOT_ACTIVE or ERROR_TRANSACTIONS_UNSUPPORTED_REMOTE or
        ERROR_EFS_NOT_ALLOWED_IN_TRANSACTION or ERROR_TRANSACTIONAL_OPEN_NOT_ALLOWED =>
            new IOException(
                $"Atomic save for existing file '{path}' requires local NTFS transaction (TxF) support, " +
                $"which is unavailable on this volume or path: {new Win32Exception(error).Message}"),
        _ => new IOException($"Transactional save failed for '{path}': {new Win32Exception(error).Message}")
    };

    private static void ValidateLeafName(string leafName)
    {
        if (string.IsNullOrEmpty(leafName) || leafName is "." or ".." || leafName.IndexOfAny(InvalidLeafChars) >= 0)
            throw new IOException($"Invalid file or directory name '{leafName}'.");
    }

    private static void DisposeHandles(List<SafeFileHandle> handles)
    {
        for (int i = handles.Count - 1; i >= 0; i--) handles[i].Dispose();
    }

    private static Exception ExceptionFromNtStatus(int status, string path, bool isDirectory) => status switch
    {
        STATUS_OBJECT_NAME_NOT_FOUND or STATUS_OBJECT_PATH_NOT_FOUND =>
            isDirectory ? new DirectoryNotFoundException($"Directory '{path}' does not exist.")
                        : new FileNotFoundException($"Could not find file '{path}'.", path),
        STATUS_ACCESS_DENIED or STATUS_MEDIA_WRITE_PROTECTED =>
            new UnauthorizedAccessException($"Access to the path '{path}' is denied."),
        STATUS_FILE_IS_A_DIRECTORY or STATUS_NOT_A_DIRECTORY =>
            new InvalidDataException($"Unexpected file system entry type at '{path}'."),
        STATUS_SHARING_VIOLATION =>
            new IOException($"The process cannot access '{path}' because it is being used by another process."),
        _ => new IOException($"File operation failed for '{path}': {new Win32Exception(unchecked((int)RtlNtStatusToDosError(status))).Message}")
    };

    [StructLayout(LayoutKind.Sequential)]
    private struct UNICODE_STRING { public ushort Length; public ushort MaximumLength; public IntPtr Buffer; }

    [StructLayout(LayoutKind.Sequential)]
    private struct OBJECT_ATTRIBUTES
    {
        public int Length; public IntPtr RootDirectory; public IntPtr ObjectName;
        public uint Attributes; public IntPtr SecurityDescriptor; public IntPtr SecurityQualityOfService;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IO_STATUS_BLOCK { public IntPtr Status; public IntPtr Information; }

    [StructLayout(LayoutKind.Sequential)]
    private struct BY_HANDLE_FILE_INFORMATION
    {
        public uint FileAttributes;
        public uint CreationTimeLow; public uint CreationTimeHigh;
        public uint LastAccessTimeLow; public uint LastAccessTimeHigh;
        public uint LastWriteTimeLow; public uint LastWriteTimeHigh;
        public uint VolumeSerialNumber; public uint FileSizeHigh; public uint FileSizeLow;
        public uint NumberOfLinks; public uint FileIndexHigh; public uint FileIndexLow;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode, IntPtr lpSecurityAttributes,
        uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle hFile, out BY_HANDLE_FILE_INFORMATION lpFileInformation);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool ReadFile(SafeFileHandle hFile, byte[] lpBuffer, uint nNumberOfBytesToRead, out uint lpNumberOfBytesRead, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool WriteFile(SafeFileHandle hFile, IntPtr lpBuffer, uint nNumberOfBytesToWrite, out uint lpNumberOfBytesWritten, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool FlushFileBuffers(SafeFileHandle hFile);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileTransactedW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode, IntPtr lpSecurityAttributes,
        uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile,
        SafeFileHandle hTransaction, IntPtr pusMiniVersion, IntPtr lpExtendedParameter);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandleW(
        SafeFileHandle hFile, [Out] char[] lpszFilePath, uint cchFilePath, uint dwFlags);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetFilePointerEx(
        SafeFileHandle hFile, long liDistanceToMove, out long lpNewFilePointer, uint dwMoveMethod);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetEndOfFile(SafeFileHandle hFile);

    [DllImport("ktmw32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateTransaction(
        IntPtr lpTransactionAttributes, IntPtr uow, uint createOptions, uint isolationLevel,
        uint isolationFlags, uint timeout, string? description);

    [DllImport("ktmw32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool CommitTransaction(SafeFileHandle transactionHandle);

    [DllImport("ktmw32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RollbackTransaction(SafeFileHandle transactionHandle);

    [DllImport("ntdll.dll")]
    private static extern int NtCreateFile(
        out IntPtr fileHandle, uint desiredAccess, ref OBJECT_ATTRIBUTES objectAttributes,
        out IO_STATUS_BLOCK ioStatusBlock, IntPtr allocationSize, uint fileAttributes,
        uint shareAccess, uint createDisposition, uint createOptions, IntPtr eaBuffer, uint eaLength);

    [DllImport("ntdll.dll")]
    private static extern int NtSetInformationFile(
        SafeFileHandle fileHandle, out IO_STATUS_BLOCK ioStatusBlock, IntPtr fileInformation,
        uint length, int fileInformationClass);

    [DllImport("ntdll.dll")]
    private static extern uint RtlNtStatusToDosError(int status);
}
