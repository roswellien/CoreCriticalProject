using System.Buffers.Binary;
using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;
using ZstdSharp;
using ZstdSharp.Unsafe;

static class PackStoreChecks
{
    private const string PackId = "test.store";
    private const string IndexName = "mw3pack-store.json";
    private const string WindowPath = "payload/window.bin";
    private static readonly byte[] Registry = Encoding.UTF8.GetBytes(
        """
        {"schema_version":2,"payload_profile":"prepared-native-v1",
         "models":[{"environment":{"MW34_ORION_MESH":"payload/mesh.bin"}}]}
        """);

    private sealed class Fixture
    {
        public Dictionary<string, byte[]> Files { get; } = new(StringComparer.Ordinal);
        public JsonObject IndexFiles { get; } = new();
        public Dictionary<string, byte[]> Blobs { get; } = new(StringComparer.Ordinal);
        public Dictionary<string, byte[]> ExtraMembers { get; } = new(StringComparer.Ordinal);

        public HashSet<string> DeflatedBlobs { get; } = new(StringComparer.Ordinal);

        // Hashes whose blob member is written twice; create mode allows duplicate entry names.
        public HashSet<string> DuplicatedBlobs { get; } = new(StringComparer.Ordinal);

        // Written as the manifest's schema_version; 1 makes the archive a legacy pack.
        public int SchemaVersion { get; set; } = 2;

        // Trailing spaces appended to the index member; they keep it valid JSON.
        public int IndexPaddingBytes { get; set; }

        public Fixture()
        {
            var shared = Encoding.UTF8.GetBytes("shared chunk");
            AddFile("payload/mesh.bin", shared, Encoding.UTF8.GetBytes("middle"),
                Encoding.UTF8.GetBytes("last"));
            AddFile("payload/shared.bin", shared);
            AddFile(WindowPath, new byte[] { 0x41 });
            AddFile("payload/empty.bin");
            AddFile("models/models.json", Registry);
        }

        public void AddFile(string path, params byte[][] parts)
        {
            Files[path] = parts.SelectMany(part => part).ToArray();
            var indexParts = new JsonArray();
            using var compressor = new Compressor();
            foreach (var part in parts)
            {
                var hash = Hash(part);
                indexParts.Add(new JsonObject { ["blob"] = hash, ["bytes"] = part.Length });
                if (!Blobs.ContainsKey(hash))
                    Blobs.Add(hash, compressor.Wrap(part).ToArray());
            }
            IndexFiles[path] = indexParts;
        }

        public JsonObject FirstPart(string path) => IndexFiles[path][0].AsObject();

        public void ReplaceWindowContent(byte[] content)
        {
            var previousHash = FirstPart(WindowPath)["blob"].GetValue<string>();
            Blobs.Remove(previousHash);
            var hash = Hash(content);
            FirstPart(WindowPath)["blob"] = hash;
            using var compressor = new Compressor();
            Blobs.Add(hash, compressor.Wrap(content).ToArray());
        }

        public void Write(string path, bool store)
        {
            var declared = new Dictionary<string, object>();
            foreach (var (name, bytes) in Files)
                declared.Add(name, new { bytes = bytes.Length, sha256 = Hash(bytes) });
            var manifest = JsonSerializer.SerializeToUtf8Bytes(new
            {
                schema_version = SchemaVersion,
                id = PackId,
                version = "1.0.0",
                name = "Store fixture",
                native_payload = new
                {
                    profile = "prepared-native-v1",
                    registry = "models/models.json",
                    path_base = "pack-root"
                },
                files = declared
            });
            using var archive = ZipFile.Open(path, ZipArchiveMode.Create);
            WriteMember(archive, "pack.json", manifest);
            if (store)
            {
                var index = new JsonObject
                {
                    ["schema_version"] = 1,
                    ["files"] = IndexFiles.DeepClone()
                };
                var indexBytes = JsonSerializer.SerializeToUtf8Bytes(index);
                if (IndexPaddingBytes > 0)
                {
                    var padded = new byte[indexBytes.Length + IndexPaddingBytes];
                    indexBytes.CopyTo(padded, 0);
                    Array.Fill(padded, (byte)' ', indexBytes.Length, IndexPaddingBytes);
                    indexBytes = padded;
                }
                WriteMember(archive, IndexName, indexBytes);
                foreach (var (hash, frame) in Blobs)
                {
                    var name = "blobs/" + hash + ".zst";
                    var level = DeflatedBlobs.Contains(hash) ? CompressionLevel.Optimal
                        : CompressionLevel.NoCompression;
                    WriteMember(archive, name, frame, level);
                    // ZipArchive in create mode allows two entries with one name.
                    if (DuplicatedBlobs.Contains(hash))
                        WriteMember(archive, name, frame, level);
                }
            }
            else
            {
                foreach (var (name, bytes) in Files)
                    WriteMember(archive, name, bytes);
            }
            foreach (var (name, bytes) in ExtraMembers)
                WriteMember(archive, name, bytes);
        }
    }

    private static string Hash(byte[] bytes)
    {
        return Convert.ToHexString(SHA256.HashData(bytes)).ToLowerInvariant();
    }

    private static void WriteMember(ZipArchive archive, string name, byte[] bytes,
        CompressionLevel level = CompressionLevel.NoCompression)
    {
        using var stream = archive.CreateEntry(name, level).Open();
        stream.Write(bytes);
    }

    private static Dictionary<string, byte[]> ReadTree(string directory)
    {
        return Directory.GetFiles(directory, "*", SearchOption.AllDirectories).ToDictionary(
            path => Path.GetRelativePath(directory, path).Replace('\\', '/'), File.ReadAllBytes,
            StringComparer.Ordinal);
    }

    private static void RequireSameTree(Dictionary<string, byte[]> expected, string directory)
    {
        var actual = ReadTree(directory);
        if (!expected.Keys.ToHashSet(StringComparer.Ordinal).SetEquals(actual.Keys) ||
            expected.Any(file => !file.Value.SequenceEqual(actual[file.Key])))
            throw new Exception("Installed store tree differs from the expected files and bytes.");
    }

    private static InvalidDataException Reject(Action action, string reason)
    {
        try { action(); }
        catch (InvalidDataException error)
        {
            if (!error.Message.Contains(reason, StringComparison.Ordinal))
                throw new Exception(
                    "Wrong rejection; expected " + reason + ", got " + error.Message, error);
            return error;
        }
        throw new Exception("Invalid store pack was accepted; expected " + reason);
    }

    private static byte[] OversizedWindowFrame()
    {
        // FHD 0 omits content size; 0x90 gives exponent 18 and windowLog 10 + 18.
        // Block header 9 is (one raw byte << 3) | last-block; no large payload is needed.
        return new byte[] { 0x28, 0xB5, 0x2F, 0xFD, 0x00, 0x90, 0x09, 0x00, 0x00, 0x41 };
    }

    private static byte[] RawRepeatedFrame(byte value, int count)
    {
        // One last raw block of repeated bytes: a valid zstd frame whose payload stays
        // compressible, so deflate really shrinks the zip member.
        var frame = new byte[9 + count];
        frame[0] = 0x28; frame[1] = 0xB5; frame[2] = 0x2F; frame[3] = 0xFD;
        frame[4] = 0x00; // Frame header: no content size, no checksum.
        frame[5] = 0x00; // Window descriptor: windowLog 10, above the block size.
        var header = (count << 3) | 1; // Last block, raw type, `count` bytes.
        frame[6] = (byte)header; frame[7] = (byte)(header >> 8); frame[8] = (byte)(header >> 16);
        for (var index = 0; index < count; index++) frame[9 + index] = value;
        return frame;
    }

    private static byte[] PaddedFrame(byte value, int paddingBytes)
    {
        // A skippable frame (magic 0x184D2A50, then its length) that the decoder reads and
        // discards, followed by a one-byte frame: a large blob that decodes to one byte.
        var frame = RawRepeatedFrame(value, 1);
        var blob = new byte[8 + paddingBytes + frame.Length];
        BinaryPrimitives.WriteUInt32LittleEndian(blob, 0x184D2A50);
        BinaryPrimitives.WriteInt32LittleEndian(blob.AsSpan(4), paddingBytes);
        frame.CopyTo(blob, 8 + paddingBytes);
        return blob;
    }

    public static void Run()
    {
        var root = Path.Combine(Path.GetTempPath(), "MW3 store checks " +
            Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var fixture = new Fixture();
            var zipPath = Path.Combine(root, "zip.mw3pack");
            var storePath = Path.Combine(root, "store.mw3pack");
            fixture.Write(zipPath, store: false);
            fixture.Write(storePath, store: true);
            var zip = PackStorage.Install(Path.Combine(root, "zip"), zipPath);
            var expected = ReadTree(zip.DirectoryPath);
            var storeRoot = Path.Combine(root, "store");
            var target = Path.Combine(storeRoot, PackId);
            var progress = new List<PackInstallProgress>();
            var activationFinished = false;
            PackStorage.Install(storeRoot, storePath,
                progress: new PackStorageChecks.CaptureProgress(value =>
                {
                    progress.Add(value);
                    if (value.IsComplete)
                    {
                        if (!activationFinished)
                            throw new Exception("Store completed before activation.");
                        RequireSameTree(expected, target);
                    }
                }),
                activated: (manifest, replacing) =>
                {
                    RequireSameTree(expected, manifest.DirectoryPath);
                    activationFinished = true;
                });
            RequireSameTree(expected, target);
            long expectedWork;
            using (var archive = ZipFile.OpenRead(storePath))
                expectedWork = archive.GetEntry("pack.json").Length +
                    2 * fixture.Files.Values.Sum(bytes => (long)bytes.Length);
            if (progress.Count < 4 || !progress[^1].IsComplete || progress[^1].Percent != 100 ||
                progress[^1].CompletedBytes != expectedWork ||
                progress[^1].TotalBytes != expectedWork ||
                progress[^2].Stage != "Activating assets" ||
                progress[^2].CompletedBytes != expectedWork ||
                progress.Take(progress.Count - 1).Any(value =>
                    value.IsComplete || value.Percent >= 100) ||
                progress.Zip(progress.Skip(1)).Any(pair =>
                    pair.Second.CompletedBytes < pair.First.CompletedBytes))
                throw new Exception(
                    "Store progress did not cover extraction, hashes and activation.");

            // Direct decoding into one byte proves the hand-built frame is valid without
            // asking a streaming decoder to allocate a 256 MiB history window.
            using (var decoder = new Decompressor())
            {
                var output = new byte[1];
                if (decoder.Unwrap(OversizedWindowFrame(), output, 0) != 1 || output[0] != 0x41)
                    throw new Exception("Oversized-window control frame is not valid zstd.");
            }

            var cases = new (string Name, Action<Fixture> Damage, string Reason)[]
            {
                ("missing blob", value => value.Blobs.Remove(
                    value.FirstPart(WindowPath)["blob"].GetValue<string>()), "Missing store blob"),
                ("extra member", value => value.ExtraMembers.Add("extra.bin", new byte[1]),
                    "Unexpected, duplicate or linked store member"),
                ("duplicate blob member", value => value.DuplicatedBlobs.Add(
                    value.FirstPart(WindowPath)["blob"].GetValue<string>()),
                    "Unexpected, duplicate or linked store member"),
                ("part sum", value => value.FirstPart(WindowPath)["bytes"] = 2,
                    "Store parts do not match the declared file size"),
                ("zero-byte part", value => value.FirstPart(WindowPath)["bytes"] = 0,
                    "Invalid store part"),
                ("conflicting blob sizes", value =>
                {
                    var parts = value.IndexFiles["payload/mesh.bin"].AsArray();
                    parts[1]["blob"] = parts[0]["blob"].GetValue<string>();
                }, "Conflicting store blob sizes"),
                ("corrupted frame", value => value.Blobs[
                    value.FirstPart(WindowPath)["blob"].GetValue<string>()] = new byte[10],
                    "Invalid store zstd frame"),
                ("truncated frame", value =>
                {
                    var hash = value.FirstPart(WindowPath)["blob"].GetValue<string>();
                    value.Blobs[hash] = value.Blobs[hash][..^1];
                }, "Invalid store zstd frame"),
                // The zstd library's default window limit is the same 2^27 value, so this
                // case proves that such a frame is refused, not that our parameter is what
                // refuses it.
                ("oversized window", value => value.Blobs[
                    value.FirstPart(WindowPath)["blob"].GetValue<string>()] =
                        OversizedWindowFrame(),
                    "Invalid store zstd frame"),
                ("expanded bytes", value => value.ReplaceWindowContent(new byte[] { 0x41, 0x42 }),
                    "Store blob exceeds declared size"),
                ("short blob", value => value.ReplaceWindowContent(Array.Empty<byte>()),
                    "Truncated store blob"),
                ("file hash", value => value.ReplaceWindowContent(new byte[] { 0x42 }),
                    "Pack hash mismatch"),
                ("missing path", value => value.IndexFiles.Remove("payload/empty.bin"),
                    "Store paths do not match the manifest"),
                ("undeclared path", value =>
                    value.IndexFiles.Add("payload/extra.bin", new JsonArray()),
                    "Store paths do not match the manifest"),
                ("oversized index", value => value.IndexPaddingBytes = 8 * 1024 * 1024 + 1,
                    "Store index is too large"),
                ("legacy schema store", value => value.SchemaVersion = 1,
                    "Store containers require schema 2"),
                ("deflated blob", value =>
                {
                    var content = Enumerable.Repeat((byte)0x41, 512).ToArray();
                    var previousHash = value.FirstPart(WindowPath)["blob"].GetValue<string>();
                    value.Blobs.Remove(previousHash);
                    var hash = Hash(content);
                    value.Files[WindowPath] = content;
                    value.FirstPart(WindowPath)["blob"] = hash;
                    value.FirstPart(WindowPath)["bytes"] = content.Length;
                    value.Blobs.Add(hash, RawRepeatedFrame(0x41, 512));
                    value.DeflatedBlobs.Add(hash);
                }, "must not be zip-compressed"),
                ("repeated padded blob", value =>
                {
                    // 90,000 one-byte parts all name one blob of about 200 KB, so a small
                    // archive would make the decoder read about 18 GB, past the 16 GiB limit.
                    // The index stays under its own 8 MiB limit at about 87 bytes a part.
                    const int partCount = 90000;
                    var hash = value.FirstPart(WindowPath)["blob"].GetValue<string>();
                    value.Files[WindowPath] = Enumerable.Repeat((byte)0x41, partCount).ToArray();
                    var parts = new JsonArray();
                    for (var number = 0; number < partCount; number++)
                        parts.Add(new JsonObject { ["blob"] = hash, ["bytes"] = 1 });
                    value.IndexFiles[WindowPath] = parts;
                    value.Blobs[hash] = PaddedFrame(0x41, paddingBytes: 200000);
                }, "Store blobs exceed the read limit")
            };
            foreach (var (name, damage, reason) in cases)
            {
                var damaged = new Fixture();
                damage(damaged);
                var archivePath = Path.Combine(root, name + ".mw3pack");
                damaged.Write(archivePath, store: true);
                progress.Clear();
                var error = Reject(() => PackStorage.Install(storeRoot, archivePath,
                    progress: new PackStorageChecks.CaptureProgress(progress.Add)), reason);
                if (name == "oversized window" &&
                    (error.InnerException is not ZstdException zstdError ||
                    zstdError.Code != ZSTD_ErrorCode.ZSTD_error_frameParameter_windowTooLarge))
                    throw new Exception("Oversized frame was not rejected by the window limit.");
                if (progress.Any(value => value.IsComplete || value.Percent >= 100))
                    throw new Exception("Rejected store reported completion: " + name);
                RequireSameTree(expected, target);
            }

            CheckMemberLimits(root, storeRoot, expected, target);
            Console.WriteLine("Store parity, progress, rejection and preservation checks passed.");
        }
        finally { PackStorage.DeleteOwnedTree(root); }
    }

    private static void CheckMemberLimits(string root, string storeRoot,
        Dictionary<string, byte[]> expected, string target)
    {
        var manyStore = new Fixture();
        manyStore.Files.Clear();
        manyStore.IndexFiles.Clear();
        manyStore.Blobs.Clear();
        manyStore.AddFile("models/models.json", Registry);
        // 65,533 mesh blobs + one registry blob + the manifest and index = 65,536.
        var parts = new byte[65533][];
        for (var number = 0; number < parts.Length; number++)
        {
            parts[number] = new byte[4];
            BinaryPrimitives.WriteInt32LittleEndian(parts[number], number);
        }
        manyStore.AddFile("payload/mesh.bin", parts);
        var storePath = Path.Combine(root, "many-store.mw3pack");
        manyStore.Write(storePath, store: true);
        using (var archive = ZipFile.OpenRead(storePath))
            if (archive.Entries.Count != 65536)
                throw new Exception("Store member-limit fixture has the wrong count.");
        Reject(() => PackStorage.Install(storeRoot, storePath), "Too many pack members");
        RequireSameTree(expected, target);

        var manyZip = new Fixture();
        for (var number = manyZip.Files.Count; number < 10000; number++)
            manyZip.Files.Add("payload/empty-" + number + ".bin", Array.Empty<byte>());
        var zipPath = Path.Combine(root, "many-zip.mw3pack");
        manyZip.Write(zipPath, store: false);
        using (var archive = ZipFile.OpenRead(zipPath))
            if (archive.Entries.Count != 10001)
                throw new Exception("Zip member-limit fixture has the wrong count.");
        Reject(() => PackStorage.Install(storeRoot, zipPath), "Too many pack members");
        RequireSameTree(expected, target);
    }
}
