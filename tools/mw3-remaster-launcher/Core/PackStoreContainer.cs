using System.IO;
using System.IO.Compression;
using System.Text.Json;
using ZstdSharp;
using ZstdSharp.Unsafe;

namespace MW3RemasterLauncher.Core;

/// <summary>Validates store archives and streams their declared files into owned staging.</summary>
internal static class PackStoreContainer
{
    internal const string IndexName = "mw3pack-store.json";
    // 65,535 is the most members a zip holds without zip64; real packs have a few thousand blobs.
    internal const int MaxMembers = 65535;
    // A part entry is about 90 bytes, so 8 MiB fits any real pack and bounds the JSON read.
    internal const int MaxIndexBytes = 8 * 1024 * 1024;
    // A part entry needs at least 85 index bytes, so the 8 MiB index limit (about 97,000
    // parts) is reached first; this is a second guard that keeps holding if the index
    // limit is ever raised.
    internal const int MaxParts = 262144;
    // 2^27 is a 128 MiB decoder window, the memory ceiling; level-19 frames use at most 8 MB.
    internal const int MaxWindowLog = 27;

    internal sealed record Part(ZipArchiveEntry Entry, long Bytes);

    internal static Dictionary<string, List<Part>> ReadIndex(ZipArchive archive,
        ZipArchiveEntry indexEntry, PackManifest manifest)
    {
        try
        {
            if (manifest.SchemaVersion != 2 || manifest.Files == null)
                throw new InvalidDataException("Store containers require schema 2.");
            if (indexEntry.Length > MaxIndexBytes)
                throw new InvalidDataException("Store index is too large.");

            using var input = indexEntry.Open();
            using var indexBytes = new MemoryStream();
            var buffer = new byte[65536];
            int count;
            // Read one extra byte at the boundary to detect a dishonest member length.
            while ((count = input.Read(buffer, 0,
                (int)Math.Min(buffer.Length, MaxIndexBytes - indexBytes.Length + 1))) != 0)
            {
                if (indexBytes.Length + count > MaxIndexBytes)
                    throw new InvalidDataException("Store index is too large.");
                indexBytes.Write(buffer, 0, count);
            }
            using var document = JsonDocument.Parse(indexBytes.ToArray());
            PackStorage.ValidateUniqueProperties(document.RootElement);
            var root = document.RootElement;
            if (root.GetProperty("schema_version").GetInt32() != 1)
                throw new InvalidDataException("Unsupported store index schema.");

            var indexFiles = root.GetProperty("files");
            var expectedPaths = new HashSet<string>(manifest.Files.Keys, StringComparer.Ordinal);
            var actualPaths = indexFiles.EnumerateObject().Select(file => file.Name);
            if (!expectedPaths.SetEquals(actualPaths))
                throw new InvalidDataException("Store paths do not match the manifest.");

            var blobSizes = new Dictionary<string, long>(StringComparer.Ordinal);
            var fileParts = new Dictionary<string, List<(string Hash, long Bytes)>>(
                StringComparer.Ordinal);
            var partCount = 0;
            foreach (var file in indexFiles.EnumerateObject())
            {
                var parts = new List<(string Hash, long Bytes)>();
                long fileBytes = 0;
                foreach (var part in file.Value.EnumerateArray())
                {
                    if (++partCount > MaxParts)
                        throw new InvalidDataException("Too many store parts.");
                    var hash = part.GetProperty("blob").GetString();
                    var bytes = part.GetProperty("bytes").GetInt64();
                    if (bytes < 1 || hash == null || hash.Length != 64 ||
                        hash.Any(character => !(character is >= '0' and <= '9' or
                            >= 'a' and <= 'f')))
                        throw new InvalidDataException("Invalid store part.");
                    if (blobSizes.TryGetValue(hash, out var previousBytes) &&
                        previousBytes != bytes)
                        throw new InvalidDataException("Conflicting store blob sizes.");
                    blobSizes[hash] = bytes;
                    fileBytes = checked(fileBytes + bytes);
                    parts.Add((hash, bytes));
                }
                if (fileBytes != manifest.Files[file.Name].Bytes)
                    throw new InvalidDataException(
                        "Store parts do not match the declared file size.");
                fileParts.Add(file.Name, parts);
            }

            var expectedMembers = new HashSet<string>(StringComparer.Ordinal)
            {
                "pack.json", IndexName
            };
            foreach (var hash in blobSizes.Keys)
                expectedMembers.Add("blobs/" + hash + ".zst");
            var members = new Dictionary<string, ZipArchiveEntry>(StringComparer.Ordinal);
            var seenNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var member in archive.Entries)
            {
                if (!seenNames.Add(member.FullName) || !expectedMembers.Contains(member.FullName) ||
                    member.FullName.EndsWith('/') ||
                    ((member.ExternalAttributes >> 16) & 0xF000) == 0x4000 ||
                    (member.ExternalAttributes & (int)FileAttributes.Directory) != 0 ||
                    ((member.ExternalAttributes >> 16) & 0xF000) == 0xA000 ||
                    (member.ExternalAttributes & (int)FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException("Unexpected, duplicate or linked store member.");
                // Blobs are stored, not deflated: requiring it keeps the bytes one part feeds
                // the zstd decoder bounded by the member's real size, so a tiny deflated member
                // cannot expand into a huge decoder input.
                if (member.FullName.StartsWith("blobs/", StringComparison.Ordinal) &&
                    member.CompressedLength != member.Length)
                    throw new InvalidDataException("Store blob must not be zip-compressed.");
                members.Add(member.FullName, member);
            }
            if (!expectedMembers.SetEquals(members.Keys))
                throw new InvalidDataException("Missing store blob.");

            // Many parts may name one blob, and a blob may carry padding the decoder skips,
            // so the bytes the decoder reads are not bounded by the archive's size. Add up
            // what every part will read and hold it to the expanded-size ceiling; real packs
            // read about 1 GB.
            long decoderInputBytes = 0;
            var result = new Dictionary<string, List<Part>>(StringComparer.Ordinal);
            foreach (var (path, parts) in fileParts)
            {
                var resolvedParts = new List<Part>();
                foreach (var part in parts)
                {
                    var blob = members["blobs/" + part.Hash + ".zst"];
                    if (blob.CompressedLength > PackStorage.MaxExpandedBytes - decoderInputBytes)
                        throw new InvalidDataException("Store blobs exceed the read limit.");
                    decoderInputBytes += blob.CompressedLength;
                    resolvedParts.Add(new Part(blob, part.Bytes));
                }
                result.Add(path, resolvedParts);
            }
            return result;
        }
        catch (Exception error) when (error is InvalidDataException or JsonException or
            InvalidOperationException or KeyNotFoundException or FormatException or
            OverflowException)
        {
            throw new InvalidDataException("manifest-invalid: " + error.Message, error);
        }
    }

    internal static void Extract(Dictionary<string, List<Part>> index, string stage,
        Action<int>? onBytes)
    {
        var buffer = new byte[65536];
        foreach (var (path, parts) in index)
        {
            var destination = PackStorage.Resolve(stage, path);
            Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            using var output = new FileStream(destination, FileMode.CreateNew);
            foreach (var part in parts)
            {
                try
                {
                    using var input = part.Entry.Open();
                    using var decoder = new DecompressionStream(input);
                    // Apply the limit before reading the frame header or allocating its window.
                    // 27 is also ZstdSharp's default; setting it keeps the ceiling from moving
                    // with the library.
                    decoder.SetParameter(ZSTD_dParameter.ZSTD_d_windowLogMax, MaxWindowLog);
                    long remaining = part.Bytes;
                    int count;
                    while ((count = decoder.Read(buffer, 0,
                        (int)Math.Min(buffer.Length, remaining + 1))) != 0)
                    {
                        if (count > remaining)
                            throw new InvalidDataException("Store blob exceeds declared size.");
                        output.Write(buffer, 0, count);
                        remaining -= count;
                        onBytes?.Invoke(count);
                    }
                    if (remaining != 0)
                        throw new InvalidDataException("Truncated store blob.");
                }
                catch (Exception error) when (error is ZstdException or EndOfStreamException)
                {
                    throw new InvalidDataException("Invalid store zstd frame: " + error.Message,
                        error);
                }
            }
        }
    }
}
