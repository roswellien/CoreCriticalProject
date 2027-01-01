using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

// Install-time checks for campaign chooser card pictures declared in a gameplay pack.
// Mirrors _campaign_picture_problems in tools/packs/check_pack.py.
public static partial class PackCheck
{
    private const int MaxCampaignTextBytes = 1_048_576;
    private const uint MaxCampaignPictureDimension = 1024;
    private static readonly char[] AsciiWhitespace = { ' ', '\t', '\r', '\n', '\v', '\f' };

    private static string? ReadBoundedUtf8Text(string packFolder, string relative, int limit,
        string what)
    {
        RefuseLinkedFiles(packFolder, relative, what);
        var path = Path.Combine(packFolder, relative.Replace('/', Path.DirectorySeparatorChar));
        FileAttributes attributes;
        try { attributes = File.GetAttributes(path); }
        catch (FileNotFoundException) { return null; }
        catch (DirectoryNotFoundException) { return null; }
        if ((attributes & (FileAttributes.Directory | FileAttributes.Device)) != 0)
            throw new InvalidDataException($"Replace the {what} with a regular file.");
        if (new FileInfo(path).Length > limit)
            throw new InvalidDataException($"Reduce the {what} to at most {limit} bytes.");

        using var stream = File.OpenRead(path);
        var buffer = new byte[limit + 1];
        int length = stream.ReadAtLeast(buffer, buffer.Length, throwOnEndOfStream: false);
        if (length > limit)
            throw new InvalidDataException($"Reduce the {what} to at most {limit} bytes.");
        int offset = length >= 3 && buffer[0] == 0xEF && buffer[1] == 0xBB && buffer[2] == 0xBF
            ? 3 : 0;
        return new UTF8Encoding(false, true).GetString(buffer, offset, length - offset);
    }

    private static bool CampaignPicturePathValid(string value)
    {
        if (string.IsNullOrEmpty(value) || value.Any(c => c < 32 || c == 127))
            return false;
        if (!PathIsSafe(value))
            return false;
        const string extension = ".rgba";
        if (value.Length <= extension.Length ||
            !value.EndsWith(extension, StringComparison.Ordinal))
            return false;
        return value[value.Length - extension.Length - 1] != '/';
    }

    private static IEnumerable<string> SplitTextLines(string text) => text.Split('\n');

    private static List<PackProblem> CampaignPictureProblems(string packFolder, JsonElement root,
        Dictionary<string, JsonElement> fileTable)
    {
        if (!root.TryGetProperty("gameplay", out var gameplay) ||
            gameplay.ValueKind != JsonValueKind.Object)
            return new();
        var gpRoot = gameplay.TryGetProperty("root", out var rootProp)
            ? rootProp.GetString() ?? "" : "";
        if (!PathIsSafe(gpRoot))
            return new();

        var modTxtKey = $"{gpRoot}/mod.txt";
        if (!fileTable.ContainsKey(modTxtKey))
            return new();

        string? modText;
        try
        {
            modText = ReadBoundedUtf8Text(packFolder, modTxtKey, MaxCampaignTextBytes, "mod.txt");
        }
        catch (Exception error) when (IsPackFault(error))
        {
            return new() { new("campaign-picture-invalid", $"{modTxtKey}: {error.Message}") };
        }
        if (modText == null)
            return new();

        var campaigns = new List<string>();
        var seenCampaigns = new HashSet<string>(StringComparer.Ordinal);
        foreach (var rawLine in SplitTextLines(modText))
        {
            var line = rawLine.Trim(AsciiWhitespace);
            if (line.Length == 0 || line[0] == '#')
                continue;
            int equals = line.IndexOf('=');
            if (equals < 0)
                continue;
            var key = line[..equals].Trim(AsciiWhitespace).ToLowerInvariant();
            if (key != "campaign")
                continue;
            var campaignRel = line[(equals + 1)..].Trim(AsciiWhitespace);
            if (campaignRel.Length > 0 && seenCampaigns.Add(campaignRel))
                campaigns.Add(campaignRel);
        }

        var problems = new List<PackProblem>();
        var checkedCampaigns = new HashSet<string>(StringComparer.Ordinal);
        foreach (var campaignRel in campaigns)
        {
            var campaignKey = CampaignManifestKey(gpRoot, campaignRel, fileTable.Keys);
            if (campaignKey == null || !checkedCampaigns.Add(campaignKey))
                continue;

            string? campaignText;
            try
            {
                campaignText = ReadBoundedUtf8Text(packFolder, campaignKey, MaxCampaignTextBytes,
                    "campaign file");
            }
            catch (Exception error) when (IsPackFault(error))
            {
                problems.Add(new("campaign-picture-invalid", $"{campaignKey}: {error.Message}"));
                continue;
            }
            if (campaignText == null)
                continue;

            bool seenPicture = false;
            int lineNumber = 0;
            foreach (var rawLine in SplitTextLines(campaignText))
            {
                lineNumber++;
                var line = rawLine.Trim(AsciiWhitespace);
                if (line.Length == 0 || line[0] == '#')
                    continue;
                int equals = line.IndexOf('=');
                if (equals < 0)
                    continue;
                var key = line[..equals].Trim(AsciiWhitespace).ToLowerInvariant();
                if (key != "picture")
                    continue;
                var where = $"{campaignKey}, line {lineNumber}";
                if (seenPicture)
                {
                    problems.Add(new("campaign-picture-invalid", $"{where}: a second picture= line"));
                    continue;
                }
                seenPicture = true;
                var pictureRel = line[(equals + 1)..].Trim(AsciiWhitespace);
                if (pictureRel.Length == 0)
                {
                    problems.Add(new("campaign-picture-invalid", $"{where}: picture= has no value"));
                    continue;
                }
                if (!CampaignPicturePathValid(pictureRel))
                {
                    problems.Add(new("campaign-picture-invalid",
                        $"{where}: use a safe relative path ending in lowercase .rgba"));
                    continue;
                }
                var pictureKey = $"{gpRoot}/{pictureRel}";
                if (!PathIsSafe(pictureKey))
                {
                    problems.Add(new("campaign-picture-invalid",
                        $"{where}: {pictureKey} exceeds pack path rules"));
                    continue;
                }
                if (!fileTable.TryGetValue(pictureKey, out var entry))
                {
                    problems.Add(new("campaign-picture-invalid",
                        $"{where}: list {pictureKey} in the manifest files table"));
                    continue;
                }
                try
                {
                    var decodedBytes = HudImageBytes(packFolder, pictureKey,
                        MaxCampaignPictureDimension, "campaign picture");
                    if (decodedBytes == null)
                    {
                        // A declared but absent file stays file-missing only.
                        continue;
                    }
                    if (!entry.TryGetProperty("format", out var format) ||
                        format.GetString() != "MW3H-v1")
                        throw new InvalidDataException(
                            "Declare format MW3H-v1 in the picture's files entry.");
                }
                catch (Exception error) when (IsPackFault(error))
                {
                    problems.Add(new("campaign-picture-invalid",
                        $"{where}, {pictureKey}: {error.Message}"));
                }
            }
        }
        return problems;
    }

    // The manifest's name for a campaign= file, or null when the manifest doesn't list it. The game
    // also opens "./camp.txt", "sub\camp.txt" and, on Windows, "CAMP.TXT", so those spellings must
    // not hide a campaign from the picture check.
    private static string? CampaignManifestKey(
        string gameplayRoot, string campaignPath, IEnumerable<string> manifestKeys)
    {
        var parts = campaignPath.Replace('\\', '/').Split('/').Where(part => part is not ("" or "."));
        var wanted = gameplayRoot + "/" + string.Join('/', parts);
        return manifestKeys.FirstOrDefault(key =>
            key.Equals(wanted, StringComparison.OrdinalIgnoreCase) && PathIsSafe(key));
    }
}
