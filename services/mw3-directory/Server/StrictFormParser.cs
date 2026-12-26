using System.Globalization;
using System.Text;

namespace Mw3Directory.Server;

/// <summary>
/// Strict application/x-www-form-urlencoded parser that rejects invalid UTF-8,
/// control characters, duplicate keys, unknown keys, and noncanonical numbers.
/// </summary>
public static class StrictFormParser
{
    private static readonly UTF8Encoding StrictUtf8 = new(
        encoderShouldEmitUTF8Identifier: false,
        throwOnInvalidBytes: true);

    public static bool TryParse(
        ReadOnlySpan<byte> rawBytes,
        IReadOnlySet<string> allowedKeys,
        out Dictionary<string, string> fields)
    {
        fields = new Dictionary<string, string>(StringComparer.Ordinal);
        if (rawBytes.IsEmpty)
        {
            return false;
        }

        int start = 0;
        while (start < rawBytes.Length)
        {
            int ampIndex = rawBytes[start..].IndexOf((byte)'&');
            ReadOnlySpan<byte> segment = ampIndex < 0
                ? rawBytes[start..]
                : rawBytes.Slice(start, ampIndex);

            if (segment.IsEmpty)
            {
                return false;
            }

            int equalsIndex = segment.IndexOf((byte)'=');
            if (equalsIndex <= 0)
            {
                return false;
            }

            ReadOnlySpan<byte> rawKey = segment[..equalsIndex];
            ReadOnlySpan<byte> rawValue = segment[(equalsIndex + 1)..];
            if (rawValue.IndexOf((byte)'=') >= 0)
            {
                return false;
            }

            if (!TryDecodeFormComponent(rawKey, out string key)
                || !TryDecodeFormComponent(rawValue, out string value))
            {
                return false;
            }

            if (!allowedKeys.Contains(key) || !fields.TryAdd(key, value))
            {
                return false;
            }

            if (ampIndex < 0)
            {
                break;
            }

            start += ampIndex + 1;
            if (start == rawBytes.Length)
            {
                // Reject trailing '&'.
                return false;
            }
        }

        return fields.Count > 0;
    }

    public static bool TryParseCanonicalInt(string raw, int min, int max, out int value)
    {
        value = 0;
        if (string.IsNullOrEmpty(raw))
        {
            return false;
        }

        // Reject leading zeros except for "0" itself.
        if (raw.Length > 1 && raw[0] == '0')
        {
            return false;
        }

        for (int i = 0; i < raw.Length; i++)
        {
            if (raw[i] is < '0' or > '9')
            {
                return false;
            }
        }

        if (!int.TryParse(raw, NumberStyles.None, CultureInfo.InvariantCulture, out int parsed))
        {
            return false;
        }

        if (parsed < min || parsed > max)
        {
            return false;
        }

        value = parsed;
        return true;
    }

    public static bool TryDecodeLowerHex(string raw, int expectedByteLength, out byte[] bytes)
    {
        bytes = Array.Empty<byte>();
        if (string.IsNullOrEmpty(raw) || raw.Length != expectedByteLength * 2)
        {
            return false;
        }

        for (int i = 0; i < raw.Length; i++)
        {
            char c = raw[i];
            bool isLowerHex = c is (>= '0' and <= '9') or (>= 'a' and <= 'f');
            if (!isLowerHex)
            {
                return false;
            }
        }

        bytes = Convert.FromHexString(raw);
        return true;
    }

    private static bool TryDecodeFormComponent(ReadOnlySpan<byte> raw, out string decoded)
    {
        decoded = string.Empty;
        byte[] output = new byte[raw.Length];
        int written = 0;

        for (int i = 0; i < raw.Length; i++)
        {
            byte current = raw[i];
            if (current == (byte)'+')
            {
                output[written++] = (byte)' ';
                continue;
            }

            if (current == (byte)'%')
            {
                if (i + 2 >= raw.Length)
                {
                    return false;
                }

                int high = ParseHexNibble(raw[i + 1]);
                int low = ParseHexNibble(raw[i + 2]);
                if (high < 0 || low < 0)
                {
                    return false;
                }

                output[written++] = (byte)((high << 4) | low);
                i += 2;
                continue;
            }

            // Reject raw controls, raw whitespace, or unencoded non-ASCII bytes.
            if (current is < 0x21 or > 0x7E)
            {
                return false;
            }

            output[written++] = current;
        }

        try
        {
            decoded = StrictUtf8.GetString(output, 0, written);
        }
        catch (DecoderFallbackException)
        {
            return false;
        }

        foreach (Rune rune in decoded.EnumerateRunes())
        {
            if (Rune.IsControl(rune))
            {
                return false;
            }
        }

        return true;
    }

    private static int ParseHexNibble(byte b)
    {
        return b switch
        {
            >= (byte)'0' and <= (byte)'9' => b - '0',
            >= (byte)'a' and <= (byte)'f' => b - 'a' + 10,
            >= (byte)'A' and <= (byte)'F' => b - 'A' + 10,
            _ => -1,
        };
    }
}
