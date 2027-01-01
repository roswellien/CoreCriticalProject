using System.Text;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Modder-facing validation for the pack-level text fields, mirroring the _validate_* rules of
/// the Python exporter (map_world.py), including the stock world names and Windows device names
/// a pack id may not use.
/// </summary>
public static class MapRules
{
    private const int MaxIdLength = 32;
    private const int MaxTitleLength = 80;
    private const int MaxAuthorLength = 80;
    private const int MaxDescriptionLength = 2000;
    private const int MaxPathLength = 240;

    private static readonly Regex IdPattern =
        new("^[a-z0-9][a-z0-9_-]{0,31}$", RegexOptions.Compiled);

    private static readonly Regex VersionPattern =
        new("^(?:0|[1-9][0-9]{0,4})\\.(?:0|[1-9][0-9]{0,4})\\.(?:0|[1-9][0-9]{0,4})$",
            RegexOptions.Compiled);

    // Names Windows treats as devices whatever their extension, so they can never be files.
    private static readonly Regex WindowsDeviceName =
        new("^(CON|CONIN\\$|CONOUT\\$|PRN|AUX|NUL|COM[0-9]|LPT[0-9])$",
            RegexOptions.Compiled | RegexOptions.IgnoreCase);

    // Matches content_report.cpp display_safe_text's path-like patterns.
    private static readonly Regex UnsafePathPattern =
        new("[a-zA-Z]:[\\\\/]|\\\\\\\\|file:[\\\\/]+",
            RegexOptions.Compiled | RegexOptions.IgnoreCase);

    // Stock worlds recognized by the runtime (pack_builder.STOCK_WORLDS).
    private static readonly HashSet<string> StockWorlds = new(StringComparer.Ordinal)
    {
        "c1", "c2", "c3", "c4", "c4b", "t1", "lab", "dev1", "dev2"
    };

    /// <summary>Null when the id is usable, otherwise a message a modder understands.</summary>
    public static string? CheckId(string? id)
    {
        if (id is null)
            return "Pack ID must be a string.";
        if (!IdPattern.IsMatch(id))
            return "Pack ID must be 1-32 lowercase ASCII letters, digits, hyphens or "
                + "underscores, starting with a letter or digit.";
        if (StockWorlds.Contains(id.ToLowerInvariant()))
            return $"'{id}' is a stock world name and cannot be a pack ID.";
        if (WindowsDeviceName.IsMatch(id))
            return $"'{id}' is a reserved Windows device name.";
        if (!PathIsSafe(id))
            return $"'{id}' is not a safe pack folder name.";
        return null;
    }

    public static string? CheckTitle(string? title)
    {
        if (title is null)
            return "Pack title must be a string.";
        if (HasControlOrLineBreak(title))
            return "Pack title must be a single line with no control characters.";
        var trimmed = title.Trim();
        if (trimmed.Length == 0 || trimmed.Length > MaxTitleLength)
            return $"Pack title must be 1-{MaxTitleLength} characters after trimming.";
        if (trimmed.Contains('\\') || trimmed.Contains('/') || trimmed.Contains(':'))
            return "Pack title must not contain '\\', '/' or ':'.";
        if (!DisplaySafeText(trimmed))
            return "Pack title contains unsafe or path-like text.";
        return null;
    }

    public static string? CheckAuthor(string? author)
    {
        if (author is null)
            return "Pack author must be a string.";
        if (HasControlOrLineBreak(author))
            return "Pack author must be a single line with no control characters.";
        var trimmed = author.Trim();
        if (trimmed.Length > MaxAuthorLength)
            return $"Pack author must be at most {MaxAuthorLength} characters.";
        if (!DisplaySafeText(trimmed))
            return "Pack author contains unsafe or path-like text.";
        return null;
    }

    public static string? CheckVersion(string? version)
    {
        if (version is null)
            return "Pack version must be a string.";
        if (HasControlOrLineBreak(version))
            return "Pack version must be a single line with no control characters.";
        if (!VersionPattern.IsMatch(version))
            return "Pack version must be X.Y.Z with 1-5 digits per component and no leading "
                + "zeros.";
        return null;
    }

    public static string? CheckDescription(string? description)
    {
        if (description is null)
            return null;
        if (HasControlOrLineBreak(description))
            return "Pack description must not contain control or line-break characters.";
        var trimmed = description.Trim();
        if (trimmed.Length > MaxDescriptionLength)
            return $"Pack description must be at most {MaxDescriptionLength} characters.";
        if (!DisplaySafeText(trimmed))
            return "Pack description contains unsafe or path-like text.";
        return null;
    }

    /// <summary>
    /// Turns a title into a valid pack id: lowercase, every run of other characters becomes one
    /// "_", no leading or trailing "_" or "-", at most 32 characters, and never a refused id.
    /// </summary>
    public static string SuggestId(string? title)
    {
        var builder = new StringBuilder();
        bool pendingSeparator = false;
        foreach (var raw in (title ?? string.Empty).ToLowerInvariant())
        {
            bool keep = raw is >= 'a' and <= 'z' or >= '0' and <= '9' or '_' or '-';
            if (keep)
            {
                builder.Append(raw);
                pendingSeparator = false;
            }
            else if (!pendingSeparator)
            {
                builder.Append('_');
                pendingSeparator = true;
            }
        }
        var candidate = builder.ToString().Trim('_', '-');
        if (candidate.Length > MaxIdLength)
            candidate = candidate.Substring(0, MaxIdLength).TrimEnd('_', '-');
        if (candidate.Length == 0)
            return "new_map";
        if (CheckId(candidate) is null)
            return candidate;
        // A stock world or device name cannot be a pack ID; the suffix makes it one.
        var suffixed = candidate + "_map";
        if (suffixed.Length > MaxIdLength)
            suffixed = suffixed.Substring(0, MaxIdLength).TrimEnd('_', '-');
        return CheckId(suffixed) is null ? suffixed : "new_map";
    }

    /// <summary>Whether a pack-relative path stays inside the pack on every OS.</summary>
    private static bool PathIsSafe(string path)
    {
        if (path.Length == 0 || path.Length > MaxPathLength || path.Contains('\\'))
            return false;
        foreach (var part in path.Split('/'))
        {
            if (part is "" or "." or "..")
                return false;
            // Windows drops a trailing dot or space, so "a." and "a" would be one file.
            if (part.EndsWith('.') || part.EndsWith(' '))
                return false;
            if (part.Any(character => character < 32))
                return false;
            if (part.Any(character => character is '<' or '>' or ':' or '"' or '|' or '?' or '*'))
                return false;
            if (WindowsDeviceName.IsMatch(part.Split('.')[0]))
                return false;
        }
        return true;
    }

    /// <summary>
    /// Rejects C0/DEL/C1 controls (including U+0085) and Unicode line/paragraph breaks: mod.txt
    /// readers split lines on these code points, so a single-line value could inject directives.
    /// </summary>
    private static bool HasControlOrLineBreak(string text)
    {
        foreach (var character in text)
        {
            int codepoint = character;
            if (codepoint <= 0x1F || codepoint >= 0x7F && codepoint <= 0x9F
                || codepoint == 0x2028 || codepoint == 0x2029)
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>Matches content_report.cpp display_safe_text's path and control rules.</summary>
    private static bool DisplaySafeText(string text)
    {
        if (text.Length > 0 && (text[0] == '/' || text[0] == '\\'))
            return false;
        if (text.Length >= 2 && IsAsciiLetter(text[0]) && text[1] == ':')
            return false;
        if (UnsafePathPattern.IsMatch(text))
            return false;
        for (int index = 0; index < text.Length; index++)
        {
            int codepoint = text[index];
            if (codepoint <= 0x1F || codepoint >= 0x7F && codepoint <= 0x9F)
                return false;
            if (index == 0 || text[index - 1] != '/')
                continue;
            char beforeSlash = index >= 2 ? text[index - 2] : '\0';
            bool allowedPrefix = index >= 2
                && (IsAsciiLetter(beforeSlash)
                    || beforeSlash >= '0' && beforeSlash <= '9'
                    || "_:/\\-".IndexOf(beforeSlash) >= 0);
            bool isWhitespace = codepoint == 0x20 || codepoint == 0xA0 || codepoint == 0x1680
                || codepoint == 0x2028 || codepoint == 0x2029 || codepoint == 0x202F
                || codepoint == 0x205F || codepoint == 0x3000
                || codepoint >= 0x2000 && codepoint <= 0x200A;
            if (!allowedPrefix && !isWhitespace)
                return false;
        }
        return true;
    }

    private static bool IsAsciiLetter(char character) =>
        character is >= 'a' and <= 'z' or >= 'A' and <= 'Z';
}
