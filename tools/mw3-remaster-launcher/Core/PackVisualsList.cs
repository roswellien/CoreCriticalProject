using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// The library's visuals.txt is the only record of enabled schema 3 visuals and their priority.
/// Callers hold the game update gate and pack storage lock while changing it.
/// </summary>
public sealed class PackVisualsList(string libraryRoot, PackEntryTicks entryTicks)
{
    private const int TextLimit = 1024 * 1024;
    private const int LineLimit = 65536;
    private static readonly Regex PackId = new(@"\A[a-z0-9][a-z0-9_-]{0,39}\z",
        RegexOptions.CultureInvariant);
    public string FilePath { get; } = Path.Combine(Path.GetFullPath(libraryRoot), "visuals.txt");

    public void RequireGameClosed()
    {
        if (entryTicks.GameIsRunning)
            throw new InvalidOperationException("Close the game before changing pack visuals.");
    }

    private void CheckPath()
    {
        PackStorage.EnsureNoLinks(Path.GetDirectoryName(FilePath)!);
        PackStorage.EnsureNoLinks(FilePath);
        if (Directory.Exists(FilePath))
            throw new InvalidDataException("The visuals.txt path is a folder, not a file.");
    }

    public bool Exists
    {
        get
        {
            CheckPath();
            return File.Exists(FilePath);
        }
    }

    /// <summary>Read exact pack= lines in file order, retaining only installed visual
    /// packs.</summary>
    public IReadOnlyList<string> Read(IEnumerable<PackManifest> installed)
    {
        CheckPath();
        byte[] bytes;
        try
        {
            using var stream = new FileStream(FilePath, FileMode.Open, FileAccess.Read,
                FileShare.ReadWrite | FileShare.Delete);
            bytes = new byte[TextLimit + 1];
            var count = 0;
            while (count < bytes.Length)
            {
                var read = stream.Read(bytes, count, bytes.Length - count);
                if (read == 0) break;
                count += read;
            }
            if (count > TextLimit)
                throw new InvalidDataException(
                    "The visuals.txt file exceeds the runtime's size limit.");
            Array.Resize(ref bytes, count);
        }
        catch (FileNotFoundException)
        {
            return [];
        }
        catch (DirectoryNotFoundException)
        {
            return [];
        }

        var available = installed.Where(pack => pack.HasVisuals).Select(pack => pack.Id)
            .ToHashSet(StringComparer.Ordinal);
        var selected = new List<string>();
        var seen = new HashSet<string>(StringComparer.Ordinal);
        var start = bytes.AsSpan().StartsWith(new byte[] { 0xef, 0xbb, 0xbf }) ? 3 : 0;
        var lineNumber = 0;
        while (start < bytes.Length)
        {
            if (++lineNumber > LineLimit)
                throw new InvalidDataException(
                    "The visuals.txt file exceeds the runtime's line limit.");
            var newline = Array.IndexOf(bytes, (byte)'\n', start);
            var end = newline < 0 ? bytes.Length : newline;
            if (newline >= 0 && end > start && bytes[end - 1] == '\r') end--;
            // Valid pack IDs are ASCII, so matching this exact grammar also rejects malformed
            // UTF-8.
            var line = Encoding.UTF8.GetString(bytes, start, end - start);
            if (line.StartsWith("pack=", StringComparison.Ordinal))
            {
                var id = line[5..];
                if (PackId.IsMatch(id) && available.Contains(id) && seen.Add(id)) selected.Add(id);
            }
            if (newline < 0) break;
            start = newline + 1;
        }
        return selected;
    }

    /// <summary>Replace the entire selection, first pack in packOrder having highest
    /// priority.</summary>
    public void Write(IEnumerable<PackManifest> packOrder, IEnumerable<string> enabledIds)
    {
        RequireGameClosed();
        CheckPath();
        var enabled = enabledIds.ToHashSet(StringComparer.Ordinal);
        var ids = packOrder.Where(pack => pack.HasVisuals && enabled.Contains(pack.Id))
            .Select(pack => pack.Id).Where(id => PackId.IsMatch(id)).Distinct(
                StringComparer.Ordinal);
        var bytes = Encoding.UTF8.GetBytes(string.Concat(ids.Select(id => "pack=" + id + "\n")));
        var temporary = FilePath + ".launcher-" + Guid.NewGuid().ToString("N") + ".new";
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write,
                FileShare.None))
            {
                stream.Write(bytes);
                stream.Flush(flushToDisk: true);
            }
            RequireGameClosed();
            CheckPath();
            File.Move(temporary, FilePath, overwrite: true);
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }
}
