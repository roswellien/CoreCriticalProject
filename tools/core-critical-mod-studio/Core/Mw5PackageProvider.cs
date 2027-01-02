using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.ExceptionServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading;
using CUE4Parse.Compression;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.FileProvider;
using CUE4Parse.FileProvider.Objects;
using CUE4Parse.UE4.Pak;
using CUE4Parse.UE4.Pak.Objects;
using CUE4Parse.UE4.Readers;
using CUE4Parse.UE4.Versions;

namespace CoreCriticalModStudio.Core;

internal sealed record Mw5ReceiptProvenance(
    string Path,
    string Sha256,
    long Bytes,
    string EngineVersion);

internal sealed record Mw5IndexProvenance(
    string Path,
    string Sha256,
    long Bytes);

internal sealed record Mw5MemberProvenance(
    string Path,
    string Sha256,
    long Bytes,
    string Container,
    string Index);

internal sealed record PakV11PreflightSummary(
    int PrimaryFileCount,
    int DirectoryCount,
    int ReferencedEntryCount,
    int DeletedEntryCount,
    long TotalBlockCount);

internal sealed class Mw5PackageProvider : AbstractFileProvider
{
    private const int MaxArchives = 256;
    private const int MaxTotalMembers = 500_000;
    private const int MaxBlocksPerEntry = 16_384;
    private const int MaxTotalBlocks = 500_000;
    private const long MemberHeaderBaseBytes = 57L;
    private const int MaxMountPointLength = 4096;
    private const long MaxReceiptBytes = 1024L * 1024;
    private const long MaxSingleIndexBytes = 64L * 1024 * 1024;
    private const long MaxAggregatePrimaryIndexBytes = 128L * 1024 * 1024;
    private const long MaxAggregateSecondaryIndexBytes = 128L * 1024 * 1024;
    private const long MaxSingleReadBytes = 64L * 1024 * 1024;
    private const long MaxTotalReadBytes = 512L * 1024 * 1024;
    private const int MaxReadCount = 4096;
    private static readonly TimeSpan OperationTimeout = TimeSpan.FromSeconds(180);
    private static readonly Encoding StrictUtf8 = new UTF8Encoding(encoderShouldEmitUTF8Identifier: false, throwOnInvalidBytes: true);
    private static readonly Encoding StrictUtf16Le = new UnicodeEncoding(bigEndian: false, byteOrderMark: false, throwOnInvalidBytes: true);
    // CUE otherwise logs export deserialization failures and returns partial objects.
    // All Studio CUE operations are serialized while this process-global switch is set.
    private static readonly object SerializationGate = new();

    private sealed record FileStamp(string FullPath, long Length, DateTime LastWriteTimeUtc);

    private readonly object _readGate = new();
    private readonly List<PakFileReader> _readers = new();
    private readonly List<FileStream> _streams = new();
    private readonly List<FileStamp> _fileStamps = new();
    private readonly Dictionary<string, Mw5IndexProvenance> _indices = new(StringComparer.Ordinal);
    private readonly Dictionary<string, Mw5MemberProvenance> _members = new(StringComparer.OrdinalIgnoreCase);

    private CancellationToken _operationToken;
    private DateTimeOffset _operationDeadlineUtc = DateTimeOffset.MaxValue;
    private long _totalReadBytes;
    private int _readCount;
    private Exception? _failure;
    private Exception? _installFailure;
    private bool _disposed;

    public DonorInstall Install { get; }
    public string BuildId { get; }
    public Mw5ReceiptProvenance Receipt { get; }
    public IReadOnlyDictionary<string, Mw5IndexProvenance> Indices => _indices;
    public IReadOnlyList<Mw5MemberProvenance> Members
    {
        get
        {
            lock (_readGate)
            {
                return _members.Values
                    .OrderBy(m => m.Path, StringComparer.OrdinalIgnoreCase)
                    .ToArray();
            }
        }
    }
    public Exception? Failure => Volatile.Read(ref _failure);

    public Mw5PackageProvider(DonorInstall install, CancellationToken cancellationToken = default)
        : base(
            QualifyInstallAndCreateVersions(install, cancellationToken, out var receipt, out var receiptStamp),
            StringComparer.OrdinalIgnoreCase)
    {
        ReadScriptData = false;
        ReadShaderMaps = false;

        Install = install;
        Receipt = receipt;
        _fileStamps.Add(receiptStamp);

        try
        {
            BuildId = MountQualifiedPaks(cancellationToken);
            VerifyMountedFilesUnchanged();
            ThrowIfFailed();
        }
        catch (Exception ex)
        {
            RecordFailure(ex);
            Dispose();
            throw;
        }
    }

    public void ThrowIfFailed()
    {
        var failure = Volatile.Read(ref _failure);
        if (failure is not null)
            ExceptionDispatchInfo.Capture(failure).Throw();
    }

    internal T LoadSingleExport<T>(string packagePath) where T : UObject
    {
        var package = LoadPackage(packagePath);
        RequireExportCount(package.ExportMapLength, packagePath);
        var matches = package.GetExports().OfType<T>().Take(2).ToArray();
        ThrowIfFailed();
        if (matches.Length != 1)
            throw new InvalidDataException($"Expected one {typeof(T).Name} export: {packagePath}");
        return matches[0];
    }

    public T RunOperation<T>(CancellationToken cancellationToken, Func<T> operation)
    {
        ArgumentNullException.ThrowIfNull(operation);
        lock (SerializationGate)
        {
            ThrowIfDisposed();
            if (_installFailure is not null)
                ExceptionDispatchInfo.Capture(_installFailure).Throw();

            _failure = null;
            _totalReadBytes = 0;
            _readCount = 0;
            var previousFatal = CUE4Parse.Globals.FatalObjectSerializationErrors;
            CUE4Parse.Globals.FatalObjectSerializationErrors = true;

            var previousToken = _operationToken;
            var previousDeadline = _operationDeadlineUtc;
            _operationToken = cancellationToken;
            _operationDeadlineUtc = DateTimeOffset.UtcNow + OperationTimeout;

            try
            {
                VerifyMountedFilesUnchanged();
                cancellationToken.ThrowIfCancellationRequested();
                var result = operation();
                ThrowIfFailed();
                VerifyMountedFilesUnchanged();
                return result;
            }
            catch (Exception ex)
            {
                RecordFailure(ex);
                throw;
            }
            finally
            {
                _operationToken = previousToken;
                _operationDeadlineUtc = previousDeadline;
                CUE4Parse.Globals.FatalObjectSerializationErrors = previousFatal;
            }
        }
    }

    internal static void RequireExportCount(int count, string packagePath)
    {
        if (count < 0 || count > 4096)
            throw new InvalidDataException($"Package export count exceeds 4096: {packagePath}");
    }

    public void VerifyMountedFilesUnchanged()
    {
        ThrowIfDisposed();
        try
        {
            foreach (var stamp in _fileStamps)
            {
                ExportSource.RequireUnlinkedPath(stamp.FullPath);
                var info = new FileInfo(stamp.FullPath);
                if (!info.Exists)
                    throw new IOException("A mounted donor archive or receipt file disappeared.");

                if (info.Length != stamp.Length || info.LastWriteTimeUtc != stamp.LastWriteTimeUtc)
                    throw new IOException("Donor install files changed while mounted; re-open the catalog.");
            }
        }
        catch (Exception ex)
        {
            _installFailure ??= ex;
            throw;
        }
    }

    public override void Dispose()
    {
        if (_disposed)
            return;

        _disposed = true;

        for (var i = _readers.Count - 1; i >= 0; i--)
            _readers[i].Dispose();

        for (var i = _streams.Count - 1; i >= 0; i--)
            _streams[i].Dispose();

        _readers.Clear();
        _streams.Clear();

        base.Dispose();
    }

    private static VersionContainer QualifyInstallAndCreateVersions(
        DonorInstall install,
        CancellationToken cancellationToken,
        out Mw5ReceiptProvenance receipt,
        out FileStamp receiptStamp)
    {
        DonorImportFeature.RequireEnabled();
        ArgumentNullException.ThrowIfNull(install);
        cancellationToken.ThrowIfCancellationRequested();

        if (string.IsNullOrWhiteSpace(install.Root) || string.IsNullOrWhiteSpace(install.PakDirectory))
            throw new ArgumentException("DonorInstall requires non-empty Root and PakDirectory.", nameof(install));

        DonorInstallDiscovery.Validate(install.Root);

        var fullRoot = Path.GetFullPath(install.Root);
        var fullPakDir = Path.GetFullPath(install.PakDirectory);
        RequireUnlinkedHierarchy(fullRoot, fullPakDir);

        (receipt, receiptStamp) = ReadAndValidateEngineReceipt(fullRoot, cancellationToken);
        return new VersionContainer(EGame.GAME_UE4_26);
    }

    private static (Mw5ReceiptProvenance Receipt, FileStamp Stamp) ReadAndValidateEngineReceipt(
        string fullRoot,
        CancellationToken cancellationToken)
    {
        string[] candidateRelativePaths =
        [
            "MW5Mercs/Binaries/Win64/MechWarrior-Win64-Shipping.target",
            "Binaries/Win64/MechWarrior-Win64-Shipping.target"
        ];

        string? matchedPath = null;
        string? matchedRelative = null;

        foreach (var relative in candidateRelativePaths)
        {
            var fullCandidate = Path.GetFullPath(Path.Combine(fullRoot, relative.Replace('/', Path.DirectorySeparatorChar)));
            if (!File.Exists(fullCandidate))
                continue;

            RequireUnlinkedHierarchy(fullRoot, fullCandidate);
            matchedPath = fullCandidate;
            matchedRelative = relative;
            break;
        }

        if (matchedPath is null || matchedRelative is null)
            throw new FileNotFoundException(
                "Missing UE4 target receipt (MechWarrior-Win64-Shipping.target); cannot qualify engine version.");

        cancellationToken.ThrowIfCancellationRequested();

        using var stream = new FileStream(matchedPath, FileMode.Open, FileAccess.Read, FileShare.Read);
        var stamp = CaptureStamp(matchedPath, stream);

        if (stream.Length <= 0 || stream.Length > MaxReceiptBytes)
            throw new InvalidDataException($"Target receipt size {stream.Length} bytes is outside allowed bounds (1..{MaxReceiptBytes}).");

        var bytes = ReadExact(stream, (int)stream.Length);
        var sha256 = ComputeSha256Hex(bytes);

        JsonNode? rootNode;
        try
        {
            rootNode = JsonNode.Parse(bytes);
        }
        catch (Exception ex)
        {
            throw new InvalidDataException("Malformed target receipt JSON.", ex);
        }

        if (rootNode?["Version"] is not JsonObject versionObj)
            throw new InvalidDataException("Target receipt is missing a valid Version object.");

        if (!TryReadInt(versionObj["MajorVersion"], out var major) ||
            !TryReadInt(versionObj["MinorVersion"], out var minor))
        {
            throw new InvalidDataException("Target receipt Version is missing MajorVersion/MinorVersion.");
        }

        if (major != 4 || minor != 26)
            throw new NotSupportedException($"Unsupported Unreal Engine version {major}.{minor}; only UE 4.26 is qualified.");

        var patch = TryReadInt(versionObj["PatchVersion"], out var p) ? p : 0;
        var branch = versionObj["BranchName"]?.GetValue<string>();
        if (!string.IsNullOrWhiteSpace(branch) &&
            !branch.Contains("4.26", StringComparison.Ordinal))
        {
            throw new NotSupportedException($"Unsupported Unreal Engine branch '{branch}'; expected UE 4.26.");
        }

        var engineVersion = string.IsNullOrWhiteSpace(branch)
            ? $"{major}.{minor}.{patch}"
            : $"{major}.{minor}.{patch} ({branch})";

        return (new Mw5ReceiptProvenance(matchedRelative, sha256, bytes.Length, engineVersion), stamp);
    }

    private string MountQualifiedPaks(CancellationToken cancellationToken)
    {
        var fullRoot = Path.GetFullPath(Install.Root);
        var fullPakDir = Path.GetFullPath(Install.PakDirectory);
        var pakPaths = EnumerateQualifiedPakPaths(fullRoot, fullPakDir, cancellationToken);

        if (pakPaths.Count == 0)
            throw new InvalidDataException("No .pak archives found in donor pak directory.");
        if (pakPaths.Count > MaxArchives)
            throw new InvalidDataException($"Archive count {pakPaths.Count} exceeds limit of {MaxArchives}.");

        var buildIdPayload = new StringBuilder();
        buildIdPayload.Append("donor-import-v1\n");
        buildIdPayload.Append($"receipt|{Receipt.Path}|{Receipt.Bytes}|{Receipt.Sha256}|{Receipt.EngineVersion}\n");

        long aggregatePrimaryBytes = 0;
        long aggregateSecondaryBytes = 0;
        long totalMountedMembers = 0;

        for (var i = 0; i < pakPaths.Count; i++)
        {
            cancellationToken.ThrowIfCancellationRequested();

            var pakPath = pakPaths[i];
            var containerId = $"pak_{i:D3}";
            var gameRelativePakPath = GetGameRelativePath(fullRoot, pakPath);

            ExportSource.RequireUnlinkedPath(pakPath);
            var stream = new FileStream(pakPath, FileMode.Open, FileAccess.Read,
                FileShare.ReadWrite | FileShare.Delete);
            _streams.Add(stream);

            var stamp = CaptureStamp(pakPath, stream);
            _fileStamps.Add(stamp);

            var reader = new PakFileReader(pakPath, stream, Versions);
            _readers.Add(reader);

            var info = reader.Info;
            if (reader.IsEncrypted || info.EncryptedIndex)
                throw new NotSupportedException($"Encrypted pak archive or index is not supported: {gameRelativePakPath}");

            var pakVersion = (int)info.Version;
            if (pakVersion != 11)
                throw new NotSupportedException($"Unsupported pak version {pakVersion} in {gameRelativePakPath}; only v11 is qualified.");

            ValidateSpan(info.IndexOffset, info.IndexSize, stamp.Length, gameRelativePakPath, "primary index");
            aggregatePrimaryBytes = checked(aggregatePrimaryBytes + info.IndexSize);
            if (aggregatePrimaryBytes > MaxAggregatePrimaryIndexBytes)
                throw new InvalidDataException($"Aggregate primary index bytes exceeded {MaxAggregatePrimaryIndexBytes}.");

            var primaryBytes = ReadSpan(stream, info.IndexOffset, (int)info.IndexSize);
            VerifyOptionalSha1(primaryBytes, info.IndexHash.Hash, $"{gameRelativePakPath}#primary");

            var primaryIndexId = $"{containerId}_primary";
            var primaryProvenance = new Mw5IndexProvenance(
                $"{gameRelativePakPath}#primary",
                ComputeSha256Hex(primaryBytes),
                primaryBytes.LongLength);
            _indices[primaryIndexId] = primaryProvenance;

            var (directoryIndexId, preflight) = PreflightSecondaryIndexes(
                primaryBytes,
                stream,
                stamp.Length,
                info.CompressionMethods,
                containerId,
                gameRelativePakPath,
                ref aggregateSecondaryBytes);

            if (checked(totalMountedMembers + preflight.ReferencedEntryCount) > MaxTotalMembers)
                throw new InvalidDataException($"Projected mounted members exceeded limit of {MaxTotalMembers}.");

            reader.Mount(StringComparer.OrdinalIgnoreCase);

            totalMountedMembers = checked(totalMountedMembers + reader.Files.Count);
            if (totalMountedMembers > MaxTotalMembers)
                throw new InvalidDataException($"Total mounted members exceeded limit of {MaxTotalMembers}.");

            var pakFileInfo = new FileInfo(pakPath);
            var pakDirInfo = pakFileInfo.Directory ?? new DirectoryInfo(fullPakDir);
            var memberIndexId = directoryIndexId ?? primaryIndexId;

            var wrapped = new Dictionary<string, GameFile>(reader.Files.Count, StringComparer.OrdinalIgnoreCase);
            foreach (var (key, value) in reader.Files)
            {
                if (value is not FPakEntry entry)
                    throw new NotSupportedException($"Unexpected non-FPakEntry file object in {gameRelativePakPath}: {value.GetType().Name}");

                wrapped[key] = new GuardedPakGameFile(
                    this,
                    pakDirInfo,
                    pakFileInfo,
                    entry,
                    containerId,
                    memberIndexId,
                    Versions);
            }

            Files.AddFiles(wrapped, reader.ReadOrder);

            buildIdPayload.Append(
                $"pak|{containerId}|{gameRelativePakPath}|{stamp.Length}|{reader.ReadOrder}|v{pakVersion}|{info.IndexOffset}|{info.IndexSize}\n");
            AppendIndexToBuildId(buildIdPayload, primaryIndexId);
            AppendIndexToBuildId(buildIdPayload, $"{containerId}_path_hash");
            AppendIndexToBuildId(buildIdPayload, $"{containerId}_directory");
        }

        return ComputeSha256Hex(Encoding.UTF8.GetBytes(buildIdPayload.ToString()));
    }

    private (string? DirectoryIndexId, PakV11PreflightSummary Summary) PreflightSecondaryIndexes(
        byte[] primaryBytes,
        FileStream stream,
        long fileLength,
        IReadOnlyList<CompressionMethod> compressionMethods,
        string containerId,
        string gameRelativePakPath,
        ref long aggregateSecondaryBytes)
    {
        var span = primaryBytes.AsSpan();
        var pos = 0;

        _ = ReadValidatedFString(span, ref pos, gameRelativePakPath, "mountPoint", MaxMountPointLength);

        var entryCount = ReadInt32(span, ref pos, gameRelativePakPath, "entryCount");
        if (entryCount < 0 || entryCount > MaxTotalMembers)
            throw new InvalidDataException($"Invalid pak entry count {entryCount} in {gameRelativePakPath}.");

        // PathHashSeed (UInt64)
        _ = ReadUInt64(span, ref pos, gameRelativePakPath, "seed");

        var hasPathHash = ReadFlag(span, ref pos, gameRelativePakPath, "hasPathHash");
        if (hasPathHash == 1)
        {
            _ = ReadAndRecordSecondaryIndex(
                span,
                ref pos,
                stream,
                fileLength,
                $"{containerId}_path_hash",
                $"{gameRelativePakPath}#path_hash",
                ref aggregateSecondaryBytes);
        }

        string? directoryIndexId = null;
        byte[] directoryBytes = Array.Empty<byte>();
        var hasFullDirectory = ReadFlag(span, ref pos, gameRelativePakPath, "hasFullDirectory");
        if (hasFullDirectory == 1)
        {
            directoryIndexId = $"{containerId}_directory";
            directoryBytes = ReadAndRecordSecondaryIndex(
                span,
                ref pos,
                stream,
                fileLength,
                directoryIndexId,
                $"{gameRelativePakPath}#directory",
                ref aggregateSecondaryBytes);
        }

        var summary = ValidatePakV11Index(
            primaryBytes,
            directoryBytes,
            fileLength,
            compressionMethods,
            gameRelativePakPath);

        return (directoryIndexId, summary);
    }

    private byte[] ReadAndRecordSecondaryIndex(
        ReadOnlySpan<byte> primarySpan,
        ref int pos,
        FileStream stream,
        long fileLength,
        string indexId,
        string displayPath,
        ref long aggregateSecondaryBytes)
    {
        var offset = ReadInt64(primarySpan, ref pos, displayPath, "offset");
        var length = ReadInt64(primarySpan, ref pos, displayPath, "length");
        var expectedSha1 = ReadBytes(primarySpan, ref pos, 20, displayPath, "sha1");

        ValidateSpan(offset, length, fileLength, displayPath, "secondary index");
        aggregateSecondaryBytes = checked(aggregateSecondaryBytes + length);
        if (aggregateSecondaryBytes > MaxAggregateSecondaryIndexBytes)
            throw new InvalidDataException($"Aggregate secondary index bytes exceeded {MaxAggregateSecondaryIndexBytes}.");

        var secondaryBytes = ReadSpan(stream, offset, (int)length);
        var actualSha1 = SHA1.HashData(secondaryBytes);
        if (!CryptographicOperations.FixedTimeEquals(actualSha1, expectedSha1))
            throw new InvalidDataException($"Secondary index SHA1 mismatch for {displayPath}.");

        _indices[indexId] = new Mw5IndexProvenance(
            displayPath,
            ComputeSha256Hex(secondaryBytes),
            secondaryBytes.LongLength);

        return secondaryBytes;
    }

    internal static PakV11PreflightSummary ValidatePakV11Index(
        ReadOnlySpan<byte> primaryBytes,
        ReadOnlySpan<byte> directoryBytes,
        long pakFileLength,
        IReadOnlyList<CompressionMethod> compressionMethods,
        string context)
    {
        if (pakFileLength <= 0)
            throw new InvalidDataException($"Invalid pak file length {pakFileLength} in {context}.");
        ArgumentNullException.ThrowIfNull(compressionMethods);

        var pos = 0;
        _ = ReadValidatedFString(primaryBytes, ref pos, context, "mountPoint", MaxMountPointLength);

        var primaryFileCount = ReadInt32(primaryBytes, ref pos, context, "fileCount");
        if (primaryFileCount < 0 || primaryFileCount > MaxTotalMembers)
            throw new InvalidDataException($"Invalid pak file count {primaryFileCount} in {context}.");

        _ = ReadUInt64(primaryBytes, ref pos, context, "pathHashSeed");

        var hasPathHash = ReadFlag(primaryBytes, ref pos, context, "hasPathHash");
        if (hasPathHash == 1)
        {
            var phOffset = ReadInt64(primaryBytes, ref pos, context, "pathHash.offset");
            var phSize = ReadInt64(primaryBytes, ref pos, context, "pathHash.size");
            _ = ReadBytes(primaryBytes, ref pos, 20, context, "pathHash.sha1");
            ValidateSpan(phOffset, phSize, pakFileLength, context, "path hash index");
        }

        var hasFullDirectory = ReadFlag(primaryBytes, ref pos, context, "hasFullDirectory");
        if (hasFullDirectory == 1)
        {
            var dirOffset = ReadInt64(primaryBytes, ref pos, context, "directory.offset");
            var dirSize = ReadInt64(primaryBytes, ref pos, context, "directory.size");
            _ = ReadBytes(primaryBytes, ref pos, 20, context, "directory.sha1");
            ValidateSpan(dirOffset, dirSize, pakFileLength, context, "directory index");
        }

        var encodedLength = ReadInt32(primaryBytes, ref pos, context, "encodedLength");
        if (encodedLength < 0 || encodedLength > primaryBytes.Length - pos)
            throw new InvalidDataException($"Invalid encoded entry length {encodedLength} in {context}.");

        var encodedBytes = primaryBytes.Slice(pos, encodedLength);
        pos += encodedLength;

        var nonEncodedCount = ReadInt32(primaryBytes, ref pos, context, "nonEncodedCount");
        if (nonEncodedCount < 0)
            throw new InvalidDataException($"Invalid negative non-encoded entry count {nonEncodedCount} in {context}.");
        if (nonEncodedCount > 0)
            throw new NotSupportedException($"Unsupported non-encoded pak entry count {nonEncodedCount} in {context}.");

        if (pos != primaryBytes.Length)
            throw new InvalidDataException($"Unexpected trailing bytes ({primaryBytes.Length - pos}) in primary index of {context}.");

        if (hasFullDirectory == 0)
        {
            if (!directoryBytes.IsEmpty)
                throw new InvalidDataException($"Unexpected directory index bytes when hasFullDirectory=0 in {context}.");
            if (primaryFileCount > 0)
                throw new NotSupportedException($"Pak v11 archive with {primaryFileCount} entries lacks a full directory index in {context}.");
            return new PakV11PreflightSummary(0, 0, 0, 0, 0);
        }

        var dpos = 0;
        var dirCount = ReadInt32(directoryBytes, ref dpos, context, "dirCount");
        if (dirCount < 0 || dirCount > MaxTotalMembers)
            throw new InvalidDataException($"Invalid directory count {dirCount} in {context}.");

        long cumulativeFiles = 0;
        var referencedEntries = 0;
        var deletedEntries = 0;
        long aggregateBlocks = 0;
        var seenPaths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        for (var d = 0; d < dirCount; d++)
        {
            var rawDir = ReadValidatedFString(directoryBytes, ref dpos, context, "directory.path", MaxMountPointLength);
            var cleanDir = ValidateAndNormalizeDirectoryPath(rawDir, context);

            var dirFileCount = ReadInt32(directoryBytes, ref dpos, context, "directory.fileCount");
            if (dirFileCount < 0)
                throw new InvalidDataException($"Negative file count {dirFileCount} in directory '{rawDir}' of {context}.");

            cumulativeFiles = checked(cumulativeFiles + dirFileCount);
            if (cumulativeFiles > primaryFileCount || cumulativeFiles > MaxTotalMembers)
            {
                throw new InvalidDataException(
                    $"Cumulative directory file count {cumulativeFiles} exceeds bound ({primaryFileCount}/{MaxTotalMembers}) in {context}.");
            }

            if ((long)dirFileCount * 8L > directoryBytes.Length - dpos)
                throw new InvalidDataException($"Truncated directory entries for '{rawDir}' in {context}.");

            for (var f = 0; f < dirFileCount; f++)
            {
                var fileName = ReadValidatedFString(directoryBytes, ref dpos, context, "directory.fileName", MaxMountPointLength);
                ValidateDirectoryFileName(fileName, context);

                var combinedPath = cleanDir.Length == 0 ? fileName : $"{cleanDir}/{fileName}";
                if (!seenPaths.Add(combinedPath))
                    throw new InvalidDataException($"Duplicate pak entry path '{combinedPath}' in {context}.");

                var encodedOffset = ReadInt32(directoryBytes, ref dpos, context, "directory.encodedOffset");
                if (encodedOffset == int.MinValue)
                {
                    deletedEntries++;
                    continue;
                }

                if (encodedOffset < 0 || encodedOffset >= encodedBytes.Length)
                {
                    throw new InvalidDataException(
                        $"Encoded entry offset {encodedOffset} out of range [0..{encodedBytes.Length - 1}] for '{combinedPath}' in {context}.");
                }

                ValidateEncodedEntry(
                    encodedBytes,
                    encodedOffset,
                    pakFileLength,
                    compressionMethods,
                    ref aggregateBlocks,
                    $"{context}:{combinedPath}");
                referencedEntries++;
            }
        }

        if (dpos != directoryBytes.Length)
            throw new InvalidDataException($"Unexpected trailing bytes ({directoryBytes.Length - dpos}) in directory index of {context}.");

        return new PakV11PreflightSummary(
            primaryFileCount,
            dirCount,
            referencedEntries,
            deletedEntries,
            aggregateBlocks);
    }

    private static void ValidateEncodedEntry(
        ReadOnlySpan<byte> encodedBytes,
        int encodedOffset,
        long pakFileLength,
        IReadOnlyList<CompressionMethod> compressionMethods,
        ref long aggregateBlocks,
        string context)
    {
        var epos = encodedOffset;
        var bits = ReadUInt32(encodedBytes, ref epos, context, "encoded.bits");

        var low6 = bits & 0x3Fu;
        _ = low6 == 63u
            ? ReadUInt32(encodedBytes, ref epos, context, "encoded.compressionBlockSize")
            : low6 << 11;

        var methodIndex = (int)((bits >> 23) & 0x3Fu);
        if (methodIndex < 0 || methodIndex >= compressionMethods.Count)
            throw new InvalidDataException($"Compression method index {methodIndex} out of range in {context}.");

        var method = compressionMethods[methodIndex];

        var isEncrypted = (bits & (1u << 22)) != 0;
        if (isEncrypted)
            throw new NotSupportedException($"Encrypted pak entry is not supported: {context}");

        var offsetIs32 = (bits & (1u << 31)) != 0;
        long entryOffset = offsetIs32
            ? ReadUInt32(encodedBytes, ref epos, context, "encoded.offset32")
            : ReadInt64(encodedBytes, ref epos, context, "encoded.offset64");
        if (entryOffset < 0 || entryOffset > pakFileLength)
            throw new InvalidDataException($"Entry offset {entryOffset} out of pak bounds ({pakFileLength}) in {context}.");

        var uncompressedIs32 = (bits & (1u << 30)) != 0;
        long uncompressedSize = uncompressedIs32
            ? ReadUInt32(encodedBytes, ref epos, context, "encoded.uncompressedSize32")
            : ReadInt64(encodedBytes, ref epos, context, "encoded.uncompressedSize64");
        if (uncompressedSize < 0)
            throw new InvalidDataException($"Negative uncompressed size {uncompressedSize} in {context}.");

        long compressedSize;
        if (method != CompressionMethod.None)
        {
            var compressedIs32 = (bits & (1u << 29)) != 0;
            compressedSize = compressedIs32
                ? ReadUInt32(encodedBytes, ref epos, context, "encoded.compressedSize32")
                : ReadInt64(encodedBytes, ref epos, context, "encoded.compressedSize64");
            if (compressedSize <= 0)
                throw new InvalidDataException($"Invalid compressed size {compressedSize} for compressed entry in {context}.");
        }
        else
        {
            compressedSize = uncompressedSize;
        }

        var blockCount = (bits >> 6) & 0xFFFFu;
        if (blockCount > MaxBlocksPerEntry)
            throw new InvalidDataException($"Compression block count {blockCount} exceeds {MaxBlocksPerEntry} in {context}.");

        aggregateBlocks = checked(aggregateBlocks + blockCount);
        if (aggregateBlocks > MaxTotalBlocks)
            throw new InvalidDataException($"Aggregate compression block count {aggregateBlocks} exceeds {MaxTotalBlocks} in {context}.");

        if (method == CompressionMethod.None)
        {
            if (blockCount != 0)
                throw new InvalidDataException($"Uncompressed entry has non-zero block count {blockCount} in {context}.");
        }
        else
        {
            if (blockCount == 0)
                throw new InvalidDataException($"Compressed entry has zero block count in {context}.");

            if (blockCount > 1)
            {
                if ((long)blockCount * 4L > encodedBytes.Length - epos)
                    throw new InvalidDataException($"Truncated block length table ({blockCount} blocks) in {context}.");

                long blockSum = 0;
                for (var b = 0; b < blockCount; b++)
                {
                    var blockLen = ReadUInt32(encodedBytes, ref epos, context, "encoded.blockLength");
                    if (blockLen == 0)
                        throw new InvalidDataException($"Compressed entry contains zero-length block in {context}.");
                    blockSum = checked(blockSum + blockLen);
                }

                if (blockSum != compressedSize)
                {
                    throw new InvalidDataException(
                        $"Compressed block length sum {blockSum} does not match compressed size {compressedSize} in {context}.");
                }
            }
        }

        long headerSize = method != CompressionMethod.None
            ? checked(MemberHeaderBaseBytes + 4L + 16L * blockCount)
            : MemberHeaderBaseBytes;
        long payloadSize = method != CompressionMethod.None ? compressedSize : uncompressedSize;
        long totalEntrySpan = checked(headerSize + payloadSize);
        if (entryOffset > pakFileLength - totalEntrySpan)
        {
            throw new InvalidDataException(
                $"Entry span ({entryOffset} + {headerSize} + {payloadSize}) exceeds pak length {pakFileLength} in {context}.");
        }
    }

    private byte[] ReadGuarded(FPakEntry entry, string containerId, string indexId)
    {
        lock (_readGate)
        {
            ThrowIfDisposed();
            ThrowIfFailed();

            try
            {
                _operationToken.ThrowIfCancellationRequested();
                if (DateTimeOffset.UtcNow > _operationDeadlineUtc)
                    throw new TimeoutException($"Donor read operation exceeded {OperationTimeout.TotalSeconds:0}s deadline.");

                if (entry.IsEncrypted)
                    throw new NotSupportedException($"Encrypted pak entry is not supported: {entry.Path}");

                ValidateCompressionMethod(entry.CompressionMethod, entry.Path);

                if (entry.Size < 0 || entry.Size > MaxSingleReadBytes)
                    throw new InvalidDataException($"Entry size {entry.Size} exceeds 64 MiB limit: {entry.Path}");

                if (_readCount >= MaxReadCount)
                    throw new InvalidDataException($"Read count limit of {MaxReadCount} exceeded.");

                if (_totalReadBytes > MaxTotalReadBytes - entry.Size)
                    throw new InvalidDataException($"Aggregate read budget of {MaxTotalReadBytes} bytes exceeded.");

                var data = entry.Read();
                if (data is null)
                    throw new InvalidDataException($"Pak entry returned null data: {entry.Path}");

                if (data.LongLength > MaxSingleReadBytes || data.LongLength != entry.Size)
                    throw new InvalidDataException(
                        $"Decoded length {data.LongLength} did not match expected size {entry.Size} for {entry.Path}.");

                if (_totalReadBytes > MaxTotalReadBytes - data.LongLength)
                    throw new InvalidDataException($"Aggregate read budget of {MaxTotalReadBytes} bytes exceeded.");

                _readCount++;
                _totalReadBytes += data.LongLength;

                var normalizedPath = NormalizeGamePath(entry.Path);
                _members[normalizedPath] = new Mw5MemberProvenance(
                    normalizedPath,
                    ComputeSha256Hex(data),
                    data.LongLength,
                    containerId,
                    indexId);

                return data;
            }
            catch (Exception ex)
            {
                RecordFailure(ex);
                throw;
            }
        }
    }

    internal static void ValidateCompressionMethod(CompressionMethod method, string entryPath)
    {
        switch (method)
        {
            case CompressionMethod.None:
            case CompressionMethod.Gzip:
            case CompressionMethod.LZ4:
            case CompressionMethod.Zstd:
                return;
            case CompressionMethod.Oodle:
            case CompressionMethod.Zlib:
                throw new NotSupportedException(
                    $"Offline unsupported compression codec '{method}' for pak entry '{entryPath}'.");
            default:
                throw new NotSupportedException(
                    $"Unsupported compression codec '{method}' for pak entry '{entryPath}'.");
        }
    }

    internal static List<string> EnumerateQualifiedPakPaths(
        string fullRoot,
        string fullPakDir,
        CancellationToken cancellationToken)
    {
        var paks = new List<string>();
        // Qualified installs keep their shipping containers directly in Paks. Do not
        // walk mod trees or let an unrelated directory tree evade the archive bound.
        int inspectedFiles = 0;
        foreach (var file in Directory.EnumerateFiles(fullPakDir))
        {
            cancellationToken.ThrowIfCancellationRequested();
            if (++inspectedFiles > 1024)
                throw new InvalidDataException("Pak directory exceeds the 1024-file discovery bound.");
            ExportSource.RequireUnlinkedPath(file);
            var ext = Path.GetExtension(file);
            if (ext.Equals(".utoc", StringComparison.OrdinalIgnoreCase) ||
                ext.Equals(".ucas", StringComparison.OrdinalIgnoreCase))
            {
                throw new NotSupportedException(
                    $"IoStore container layout ({Path.GetFileName(file)}) is not supported; only standalone UE4.26 .pak archives are qualified.");
            }
            if (ext.Equals(".pak", StringComparison.OrdinalIgnoreCase))
            {
                if (paks.Count >= MaxArchives)
                    throw new InvalidDataException($"Archive count exceeds {MaxArchives}.");
                paks.Add(file);
            }
        }

        paks.Sort((a, b) => StringComparer.OrdinalIgnoreCase.Compare(
            GetGameRelativePath(fullRoot, a),
            GetGameRelativePath(fullRoot, b)));

        return paks;
    }

    private static void RequireUnlinkedHierarchy(string rootPath, string targetPath)
    {
        var normalizedRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(rootPath));
        var normalizedTarget = Path.TrimEndingDirectorySeparator(Path.GetFullPath(targetPath));

        ExportSource.RequireUnlinkedPath(normalizedRoot);

        if (string.Equals(normalizedRoot, normalizedTarget, StringComparison.OrdinalIgnoreCase))
            return;

        var prefix = normalizedRoot + Path.DirectorySeparatorChar;
        if (!normalizedTarget.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("Target path escapes the donor install root.");

        var relative = normalizedTarget[prefix.Length..];
        var current = normalizedRoot;
        foreach (var part in relative.Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries))
        {
            current = Path.Combine(current, part);
            ExportSource.RequireUnlinkedPath(current);
        }
    }

    private void AppendIndexToBuildId(StringBuilder sb, string indexId)
    {
        if (_indices.TryGetValue(indexId, out var index))
            sb.Append($"index|{indexId}|{index.Path}|{index.Bytes}|{index.Sha256}\n");
    }

    private void RecordFailure(Exception ex)
    {
        Interlocked.CompareExchange(ref _failure, ex, null);
    }

    private void ThrowIfDisposed()
    {
        if (_disposed)
            throw new ObjectDisposedException(nameof(Mw5PackageProvider));
    }

    private static FileStamp CaptureStamp(string fullPath, FileStream stream)
    {
        var info = new FileInfo(fullPath);
        return new FileStamp(fullPath, stream.Length, info.LastWriteTimeUtc);
    }

    private static string GetGameRelativePath(string fullRoot, string fullPath)
    {
        var relative = Path.GetRelativePath(fullRoot, fullPath);
        if (relative.StartsWith("..", StringComparison.Ordinal) || Path.IsPathRooted(relative))
            throw new InvalidOperationException("Path is outside donor install root.");

        return NormalizeGamePath(relative);
    }

    internal static string NormalizeGamePath(string path) =>
        path.Replace('\\', '/').TrimStart('/');

    private static void ValidateSpan(long offset, long length, long fileLength, string context, string label)
    {
        if (offset < 0 || length <= 0 || length > MaxSingleIndexBytes || offset > fileLength || length > fileLength - offset)
            throw new InvalidDataException($"Invalid {label} span ({offset}, {length}) in {context}.");
    }

    private static byte[] ReadSpan(FileStream stream, long offset, int length)
    {
        stream.Seek(offset, SeekOrigin.Begin);
        return ReadExact(stream, length);
    }

    private static byte[] ReadExact(Stream stream, int length)
    {
        var buffer = new byte[length];
        var total = 0;
        while (total < length)
        {
            var read = stream.Read(buffer, total, length - total);
            if (read <= 0)
                throw new EndOfStreamException($"Unexpected EOF after {total} of {length} bytes.");

            total += read;
        }

        return buffer;
    }

    private static void VerifyOptionalSha1(byte[] data, byte[]? expectedSha1, string context)
    {
        if (expectedSha1 is null || expectedSha1.Length != 20)
            return;

        var hasNonZero = false;
        for (var i = 0; i < expectedSha1.Length; i++)
        {
            if (expectedSha1[i] != 0)
            {
                hasNonZero = true;
                break;
            }
        }

        if (!hasNonZero)
            return;

        var actual = SHA1.HashData(data);
        if (!CryptographicOperations.FixedTimeEquals(actual, expectedSha1))
            throw new InvalidDataException($"Primary index SHA1 mismatch for {context}.");
    }

    private static string ReadValidatedFString(
        ReadOnlySpan<byte> span,
        ref int pos,
        string context,
        string fieldName,
        int maxChars)
    {
        var length = ReadInt32(span, ref pos, context, $"{fieldName}.length");
        if (length == 0)
            return string.Empty;

        if (length == int.MinValue)
            throw new InvalidDataException($"Invalid {fieldName} length in {context}.");

        string value;
        if (length > 0)
        {
            if (length > maxChars)
                throw new InvalidDataException($"{fieldName} length {length} exceeds {maxChars} in {context}.");
            if (length > span.Length - pos)
                throw new InvalidDataException($"Truncated {fieldName} in {context}.");

            var raw = span.Slice(pos, length);
            pos += length;

            if (raw[^1] != 0)
                throw new InvalidDataException($"Missing NUL terminator in {fieldName} of {context}.");

            var textBytes = raw[..^1];
            if (textBytes.IndexOf((byte)0) >= 0)
                throw new InvalidDataException($"Embedded NUL byte in {fieldName} of {context}.");

            try
            {
                value = StrictUtf8.GetString(textBytes);
            }
            catch (DecoderFallbackException ex)
            {
                throw new InvalidDataException($"Malformed UTF-8 in {fieldName} of {context}.", ex);
            }
        }
        else
        {
            var charCount = -length;
            if (charCount > maxChars)
                throw new InvalidDataException($"UTF-16 {fieldName} length {charCount} exceeds {maxChars} in {context}.");
            var byteCount = charCount * 2L;
            if (byteCount > span.Length - pos)
                throw new InvalidDataException($"Truncated UTF-16 {fieldName} in {context}.");

            var raw = span.Slice(pos, (int)byteCount);
            pos += (int)byteCount;

            if (raw[^2] != 0 || raw[^1] != 0)
                throw new InvalidDataException($"Missing UTF-16 NUL terminator in {fieldName} of {context}.");

            var textBytes = raw[..^2];
            try
            {
                value = StrictUtf16Le.GetString(textBytes);
            }
            catch (DecoderFallbackException ex)
            {
                throw new InvalidDataException($"Malformed UTF-16 in {fieldName} of {context}.", ex);
            }

            if (value.IndexOf('\0') >= 0)
                throw new InvalidDataException($"Embedded NUL character in {fieldName} of {context}.");
        }

        for (var i = 0; i < value.Length; i++)
        {
            if (value[i] < 32)
                throw new InvalidDataException($"Control character in {fieldName} of {context}.");
        }

        return value;
    }

    private static string ValidateAndNormalizeDirectoryPath(string rawDir, string context)
    {
        if (rawDir.IndexOf('\\') >= 0 || rawDir.IndexOf(':') >= 0 || rawDir.Contains("//", StringComparison.Ordinal))
            throw new InvalidDataException($"Unsafe directory path '{rawDir}' in {context}.");

        var trimmed = rawDir.Trim('/');
        if (trimmed.Length == 0)
            return string.Empty;

        var segments = trimmed.Split('/');
        for (var i = 0; i < segments.Length; i++)
        {
            var seg = segments[i];
            if (seg.Length == 0 || seg == "." || seg == "..")
                throw new InvalidDataException($"Escape or empty segment in directory path '{rawDir}' of {context}.");
        }

        return trimmed;
    }

    private static void ValidateDirectoryFileName(string fileName, string context)
    {
        if (string.IsNullOrWhiteSpace(fileName) ||
            fileName == "." ||
            fileName == ".." ||
            fileName.IndexOf('/') >= 0 ||
            fileName.IndexOf('\\') >= 0 ||
            fileName.IndexOf(':') >= 0)
        {
            throw new InvalidDataException($"Unsafe pak file name '{fileName}' in {context}.");
        }
    }

    private static int ReadFlag(ReadOnlySpan<byte> span, ref int pos, string context, string name)
    {
        var flag = ReadInt32(span, ref pos, context, name);
        if (flag != 0 && flag != 1)
            throw new InvalidDataException($"Invalid boolean flag {name}={flag} in {context}.");
        return flag;
    }

    private static int ReadInt32(ReadOnlySpan<byte> span, ref int pos, string context, string name)
    {
        if (pos + 4 > span.Length)
            throw new InvalidDataException($"Truncated {name} in {context}.");
        var value = BinaryPrimitives.ReadInt32LittleEndian(span.Slice(pos, 4));
        pos += 4;
        return value;
    }

    private static uint ReadUInt32(ReadOnlySpan<byte> span, ref int pos, string context, string name)
    {
        if (pos + 4 > span.Length)
            throw new InvalidDataException($"Truncated {name} in {context}.");
        var value = BinaryPrimitives.ReadUInt32LittleEndian(span.Slice(pos, 4));
        pos += 4;
        return value;
    }

    private static long ReadInt64(ReadOnlySpan<byte> span, ref int pos, string context, string name)
    {
        if (pos + 8 > span.Length)
            throw new InvalidDataException($"Truncated {name} in {context}.");
        var value = BinaryPrimitives.ReadInt64LittleEndian(span.Slice(pos, 8));
        pos += 8;
        return value;
    }

    private static ulong ReadUInt64(ReadOnlySpan<byte> span, ref int pos, string context, string name)
    {
        if (pos + 8 > span.Length)
            throw new InvalidDataException($"Truncated {name} in {context}.");
        var value = BinaryPrimitives.ReadUInt64LittleEndian(span.Slice(pos, 8));
        pos += 8;
        return value;
    }

    private static ReadOnlySpan<byte> ReadBytes(ReadOnlySpan<byte> span, ref int pos, int count, string context, string name)
    {
        if (pos + count > span.Length)
            throw new InvalidDataException($"Truncated {name} in {context}.");
        var slice = span.Slice(pos, count);
        pos += count;
        return slice;
    }

    private static bool TryReadInt(JsonNode? node, out int value)
    {
        value = 0;
        return node is JsonValue jv && jv.TryGetValue(out value);
    }

    private static string ComputeSha256Hex(ReadOnlySpan<byte> data) =>
        Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant();

    private sealed class GuardedPakGameFile : OsGameFile
    {
        private readonly Mw5PackageProvider _provider;
        private readonly FPakEntry _entry;
        private readonly string _containerId;
        private readonly string _indexId;

        public GuardedPakGameFile(
            Mw5PackageProvider provider,
            DirectoryInfo pakDirectory,
            FileInfo actualPakFile,
            FPakEntry entry,
            string containerId,
            string indexId,
            VersionContainer versions)
            : base(pakDirectory, actualPakFile, "", versions)
        {
            _provider = provider;
            _entry = entry;
            _containerId = containerId;
            _indexId = indexId;
            Path = entry.Path;
            Size = entry.Size;
        }

        public override byte[] Read() =>
            _provider.ReadGuarded(_entry, _containerId, _indexId);

        public override FArchive CreateReader() =>
            new FByteArchive(Path, Read(), Versions);
    }
}
