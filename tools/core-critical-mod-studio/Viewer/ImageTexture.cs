using System.IO;
using HelixToolkit.SharpDX;

namespace CoreCriticalModStudio.Viewer;

/// <summary>
/// A texture from the bytes of an image file. The viewer loads a texture again whenever the scene
/// is built again or gets another graphics device. A texture made from one stream is gone by then,
/// because its stream was closed after the first time, and the surface becomes invisible.
/// </summary>
internal sealed class ImageTexture(byte[] image) : ITextureInfoLoader
{
    public static TextureModel Create(byte[] image) =>
        new(Guid.NewGuid(), new ImageTexture(image));

    public TextureInfo Load(Guid id) => new(new MemoryStream(image, writable: false));

    public void Complete(Guid id, TextureInfo? info, bool succeeded) => info?.Texture?.Dispose();
}
