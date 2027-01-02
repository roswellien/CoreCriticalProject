using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Runtime.InteropServices;
using AssetRipper.TextureDecoder.Bc;
using CUE4Parse.UE4.Assets.Exports.Texture;
using CUE4Parse_Conversion.Textures;
using SkiaSharp;

namespace CoreCriticalModStudio.Core;

public sealed record Mw5DonorSelection(
    string InstallRoot,
    string VariantId,
    string BuildId,
    bool IncludeCockpit);

public sealed record Mw5DonorVariant(
    string Chassis,
    string Variant,
    string Id,
    bool CockpitAvailable,
    string? ThumbnailPath);

public sealed class Mw5DonorCatalog : IDisposable
{
    private const int MaxVariants = 4096;
    private const int MaxThumbnailDimension = 1024;

    private static readonly HashSet<EPixelFormat> SupportedThumbnailFormats =
    [
        EPixelFormat.PF_DXT1,
        EPixelFormat.PF_DXT5,
        EPixelFormat.PF_BC4,
        EPixelFormat.PF_BC5,
        EPixelFormat.PF_BC6H,
        EPixelFormat.PF_BC7,
        EPixelFormat.PF_B8G8R8A8,
        EPixelFormat.PF_G8
    ];

    private bool _disposed;

    public DonorInstall Install { get; }
    public string BuildId { get; }
    public IReadOnlyList<Mw5DonorVariant> Variants { get; }
    internal Mw5PackageProvider Provider { get; }

    private Mw5DonorCatalog(
        DonorInstall install,
        Mw5PackageProvider provider,
        IReadOnlyList<Mw5DonorVariant> variants)
    {
        Install = install;
        Provider = provider;
        BuildId = provider.BuildId;
        Variants = variants;
    }

    public static Mw5DonorCatalog Open(DonorInstall install, CancellationToken cancellationToken = default)
    {
        DonorImportFeature.RequireEnabled();
        ArgumentNullException.ThrowIfNull(install);

        var provider = new Mw5PackageProvider(install, cancellationToken);
        try
        {
            var variants = BuildVariantsFromIndex(provider, cancellationToken);
            provider.VerifyMountedFilesUnchanged();
            provider.ThrowIfFailed();
            return new Mw5DonorCatalog(install, provider, variants);
        }
        catch
        {
            provider.Dispose();
            throw;
        }
    }

    public byte[]? ReadThumbnail(Mw5DonorVariant variant, CancellationToken cancellationToken = default)
    {
        DonorImportFeature.RequireEnabled();
        ThrowIfDisposed();
        ArgumentNullException.ThrowIfNull(variant);

        if (string.IsNullOrWhiteSpace(variant.ThumbnailPath))
            return null;

        if (!Provider.Files.TryGetValue(variant.ThumbnailPath, out _))
            return null;

        return Provider.RunOperation(cancellationToken, () =>
        {
            var texture = Provider.LoadSingleExport<UTexture2D>(variant.ThumbnailPath);
            Provider.ThrowIfFailed();

            if (texture is null)
                throw new InvalidDataException($"Thumbnail asset did not resolve to UTexture2D: {variant.ThumbnailPath}");

            var firstMip = texture.GetFirstMip();
            if (firstMip is null)
                throw new InvalidDataException($"Thumbnail texture has no readable mip: {variant.ThumbnailPath}");

            if (firstMip.SizeX <= 0 || firstMip.SizeY <= 0 ||
                firstMip.SizeX > MaxThumbnailDimension || firstMip.SizeY > MaxThumbnailDimension)
            {
                throw new InvalidDataException(
                    $"Thumbnail dimensions {firstMip.SizeX}x{firstMip.SizeY} exceed {MaxThumbnailDimension}x{MaxThumbnailDimension}: {variant.ThumbnailPath}");
            }

            if (!SupportedThumbnailFormats.Contains(texture.Format))
                throw new NotSupportedException(
                    $"Unsupported thumbnail texture pixel format '{texture.Format}': {variant.ThumbnailPath}");

            using var bitmap = DecodeOrdinaryTexture(texture);
            Provider.ThrowIfFailed();

            if (bitmap is null)
                throw new InvalidDataException($"Failed to decode thumbnail texture: {variant.ThumbnailPath}");

            if (bitmap.Width <= 0 || bitmap.Height <= 0 ||
                bitmap.Width > MaxThumbnailDimension || bitmap.Height > MaxThumbnailDimension)
            {
                throw new InvalidDataException(
                    $"Decoded thumbnail dimensions {bitmap.Width}x{bitmap.Height} exceed {MaxThumbnailDimension}x{MaxThumbnailDimension}: {variant.ThumbnailPath}");
            }

            using var encoded = bitmap.Encode(SKEncodedImageFormat.Png, 100);
            if (encoded is null)
                throw new InvalidDataException($"Failed to encode thumbnail PNG: {variant.ThumbnailPath}");

            return encoded.ToArray();
        });
    }

    internal static SKBitmap? DecodeOrdinaryTexture(UTexture2D texture)
    {
        // The library's virtual-texture branch ignores ordinary mip dimensions and
        // can allocate a tiled surface first. It is outside this qualified reader.
        if (texture.PlatformData?.VTData is not null)
            throw new NotSupportedException("Virtual textures are not qualified for MW5 donor import.");
        var mip = texture.GetFirstMip()
            ?? throw new InvalidDataException("Texture has no readable mip.");
        if (mip.SizeZ != 1 || mip.SizeX <= 0 || mip.SizeY <= 0
            || mip.SizeX > 4096 || mip.SizeY > 4096)
            throw new InvalidDataException("Only bounded, ordinary 2D texture mips are supported.");
        long blocks = checked(((long)mip.SizeX + 3) / 4 * (((long)mip.SizeY + 3) / 4));
        long expected = texture.Format switch
        {
            EPixelFormat.PF_DXT1 or EPixelFormat.PF_BC4 => blocks * 8,
            EPixelFormat.PF_DXT5 or EPixelFormat.PF_BC5
                or EPixelFormat.PF_BC6H or EPixelFormat.PF_BC7 => blocks * 16,
            EPixelFormat.PF_B8G8R8A8 => checked((long)mip.SizeX * mip.SizeY * 4),
            EPixelFormat.PF_G8 => checked((long)mip.SizeX * mip.SizeY),
            _ => throw new NotSupportedException($"Unsupported texture format: {texture.Format}.")
        };
        var data = mip.BulkData.Data
            ?? throw new InvalidDataException("Texture mip data is missing.");
        if (data.LongLength != expected)
            throw new InvalidDataException("Texture mip bytes do not match its declared dimensions/format.");
        if (texture.Format is not (EPixelFormat.PF_BC6H or EPixelFormat.PF_BC7))
            return texture.Decode(mip);

        // Select the managed codec directly; do not mutate the library's global
        // decoder setting or load the optional CUE4Parse native codec binary.
        byte[] pixels;
        if (texture.Format == EPixelFormat.PF_BC6H)
            Bc6h.Decompress(data, mip.SizeX, mip.SizeY, false, out pixels);
        else
            Bc7.Decompress(data, mip.SizeX, mip.SizeY, out pixels);
        if (pixels.LongLength != checked((long)mip.SizeX * mip.SizeY * 4))
            throw new InvalidDataException("Managed texture decoder returned an unexpected byte count.");
        var bitmap = new SKBitmap(mip.SizeX, mip.SizeY, SKColorType.Bgra8888, SKAlphaType.Unpremul);
        try
        {
            Marshal.Copy(pixels, 0, bitmap.GetPixels(), pixels.Length);
            return bitmap;
        }
        catch
        {
            bitmap.Dispose();
            throw;
        }
    }

    public void Dispose()
    {
        if (_disposed)
            return;

        _disposed = true;
        Provider.Dispose();
    }

    private static IReadOnlyList<Mw5DonorVariant> BuildVariantsFromIndex(
        Mw5PackageProvider provider,
        CancellationToken cancellationToken) =>
        BuildVariantsFromPaths(provider.Files.Values.Select(file => file.Path), cancellationToken);

    internal static IReadOnlyList<Mw5DonorVariant> BuildVariantsFromPaths(
        IEnumerable<string> paths, CancellationToken cancellationToken)
    {
        var mdaEntries = new Dictionary<string, (string Chassis, string Variant, string Id)>(StringComparer.OrdinalIgnoreCase);
        var cockpitChassis = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var thumbnailsByChassis = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        foreach (var path in paths)
        {
            cancellationToken.ThrowIfCancellationRequested();

            var normalizedPath = Mw5PackageProvider.NormalizeGamePath(path);
            if (!normalizedPath.EndsWith(".uasset", StringComparison.OrdinalIgnoreCase))
                continue;

            var segments = normalizedPath.Split('/', StringSplitOptions.RemoveEmptyEntries);

            if (TryMatchMda(segments, out var chassis, out var variant))
            {
                if (!mdaEntries.ContainsKey(normalizedPath))
                {
                    if (mdaEntries.Count >= MaxVariants)
                        throw new InvalidDataException($"Donor catalog exceeded limit of {MaxVariants} variants.");

                    mdaEntries[normalizedPath] = (chassis, variant, normalizedPath);
                }

                continue;
            }

            if (TryMatchCockpit(segments, out var cockpitChassisName))
            {
                cockpitChassis.Add(cockpitChassisName);
                continue;
            }

            if (TryMatchThumbnail(segments, out var thumbChassisName) &&
                !thumbnailsByChassis.ContainsKey(thumbChassisName))
            {
                thumbnailsByChassis[thumbChassisName] = normalizedPath;
            }
        }

        return mdaEntries.Values
            .OrderBy(v => v.Chassis, StringComparer.OrdinalIgnoreCase)
            .ThenBy(v => v.Variant, StringComparer.OrdinalIgnoreCase)
            .ThenBy(v => v.Id, StringComparer.OrdinalIgnoreCase)
            .Select(v => new Mw5DonorVariant(
                v.Chassis,
                v.Variant,
                v.Id,
                cockpitChassis.Contains(v.Chassis),
                thumbnailsByChassis.TryGetValue(v.Chassis, out var thumbPath) ? thumbPath : null))
            .ToArray();
    }

    private static bool TryMatchMda(string[] segments, out string chassis, out string variant)
    {
        chassis = string.Empty;
        variant = string.Empty;

        // .../Objects/Mechs/<Chassis>/MDA/<Variant>_MDA.uasset
        if (segments.Length < 5)
            return false;

        var fileName = segments[^1];
        const string suffix = "_MDA.uasset";
        if (!fileName.EndsWith(suffix, StringComparison.OrdinalIgnoreCase) || fileName.Length <= suffix.Length)
            return false;

        if (!segments[^2].Equals("MDA", StringComparison.OrdinalIgnoreCase))
            return false;

        var chassisSegment = segments[^3];
        if (string.IsNullOrWhiteSpace(chassisSegment))
            return false;

        if (!HasMechNamespacePrefix(segments, segments.Length - 3))
        {
            return false;
        }

        chassis = chassisSegment;
        variant = fileName[..^suffix.Length];
        return !string.IsNullOrWhiteSpace(variant);
    }

    private static bool TryMatchCockpit(string[] segments, out string chassis)
    {
        chassis = string.Empty;

        // .../Objects/Mechs/<Chassis>/Model/Cockpit/.../*_SKM.uasset
        if (segments.Length < 6)
            return false;

        var fileName = segments[^1];
        const string suffix = "_SKM.uasset";
        if (!fileName.EndsWith(suffix, StringComparison.OrdinalIgnoreCase) || fileName.Length <= suffix.Length)
            return false;

        for (var i = segments.Length - 3; i >= 1; i--)
        {
            if (segments[i].Equals("Model", StringComparison.OrdinalIgnoreCase) &&
                segments[i + 1].Equals("Cockpit", StringComparison.OrdinalIgnoreCase) &&
                HasMechNamespacePrefix(segments, i - 1))
            {
                chassis = segments[i - 1];
                return true;
            }
        }

        return false;
    }

    private static bool HasMechNamespacePrefix(string[] segments, int chassisIndex)
    {
        // Installed content can group chassis below Mechs (for example CLANS).
        // Preserve the actual chassis directory instead of treating the group as it.
        for (int index = 0; index + 1 < chassisIndex; index++)
        {
            if (segments[index].Equals("Objects", StringComparison.OrdinalIgnoreCase)
                && segments[index + 1].Equals("Mechs", StringComparison.OrdinalIgnoreCase))
                return true;
        }
        return false;
    }

    private static bool TryMatchThumbnail(string[] segments, out string chassis)
    {
        chassis = string.Empty;

        // .../UI/Textures/Battlemechs/<Chassis>_UIX.uasset
        if (segments.Length < 4)
            return false;

        var fileName = segments[^1];
        const string suffix = "_UIX.uasset";
        if (!fileName.EndsWith(suffix, StringComparison.OrdinalIgnoreCase) || fileName.Length <= suffix.Length)
            return false;

        if (!segments[^2].Equals("Battlemechs", StringComparison.OrdinalIgnoreCase) ||
            !segments[^3].Equals("Textures", StringComparison.OrdinalIgnoreCase) ||
            !segments[^4].Equals("UI", StringComparison.OrdinalIgnoreCase))
        {
            return false;
        }

        chassis = fileName[..^suffix.Length];
        return !string.IsNullOrWhiteSpace(chassis);
    }

    private void ThrowIfDisposed()
    {
        if (_disposed)
            throw new ObjectDisposedException(nameof(Mw5DonorCatalog));
    }

    internal static Mw5DonorVariant RequireVariant(IReadOnlyList<Mw5DonorVariant> variants, string id) =>
        variants.FirstOrDefault(value => string.Equals(value.Id, id, StringComparison.OrdinalIgnoreCase))
        ?? throw new KeyNotFoundException($"Selected MW5 variant '{id}' was not found in catalog.");

    internal static void RequireMatchingBuild(string selected, string mounted)
    {
        if (!string.Equals(selected, mounted, StringComparison.Ordinal))
            throw new InvalidOperationException(
                $"Donor build mismatch: selection BuildId '{selected}' does not match mounted '{mounted}'.");
    }
}
