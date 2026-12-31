using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;

namespace MW3RemasterLauncher;

/// <summary>
/// Plays a local movie file through Windows' Media Foundation, as the game does.
/// WPF's own MediaElement needs the old Windows Media Player, which some Windows installs
/// don't have (#1304). The picture is drawn into a child window, fitted with black bars.
/// </summary>
public sealed class MoviePlayer : HwndHost
{
    /// <summary>Raised on the UI thread with text for the user when a movie can't be played.</summary>
    public event Action<string>? Failed;

    private const uint MediaFoundationVersion = 0x00020070; // MF_VERSION
    private const uint StartupLite = 1; // MFSTARTUP_LITE: no network, only local files are played
    // WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | SS_BLACKRECT
    private const int ChildVisibleBlack = 0x40000000 | 0x10000000 | 0x02000000 | 0x00000004;
    private const uint ErrorEvent = 5; // MF_MEDIA_ENGINE_EVENT_ERROR

    private static readonly Guid MediaEngineFactoryClass = new("b44392da-499b-446b-a4cb-005fead0e6d5");
    private static readonly Guid CallbackAttribute = new("c60381b8-83a4-41f8-a3d0-de05076849a9");
    private static readonly Guid PlaybackWindowAttribute = new("d988879b-67c9-4d92-baa7-6eadd446039d");

    private IMFMediaEngineEx? engine;
    private EngineEvents? events;
    private bool mediaFoundationStarted;
    private string? movie;
    private string? startFailure;

    /// <summary>Loads the movie and starts playing it, now or once the window is up.</summary>
    public void Open(string path)
    {
        movie = path;
        if (startFailure != null) ReportLater(path, startFailure);
        else if (engine != null) Run(() => engine.SetSource(path));
    }

    public void Play() => Run(() => engine?.Play());

    public void Pause() => Run(() => engine?.Pause());

    public void Restart() => Run(() =>
    {
        engine?.SetCurrentTime(0);
        engine?.Play();
    });

    /// <summary>What to tell the user when <paramref name="path"/> can't be played.</summary>
    public static string FailureText(string path, string details) =>
        "Windows could not play this movie.\n\n" +
        "Its built-in video support (H.264 and AAC) may be missing. Stripped-down copies of Windows " +
        "and Windows N leave it out. On Windows N, add the Media Feature Pack in Windows' optional features.\n\n" +
        "The movie is an MP4 file, so another video player may also play it:\n" + path + "\n\nDetails: " + details;

    protected override HandleRef BuildWindowCore(HandleRef parent)
    {
        var window = CreateWindowEx(0, "static", "", ChildVisibleBlack, 0, 0, 1, 1, parent.Handle, 0, 0, 0);
        if (window == 0) throw new System.ComponentModel.Win32Exception();
        try
        {
            StartEngine(window);
        }
        // A Windows without Media Foundation has no mfplat.dll, or not its media engine.
        catch (Exception error) when (error is DllNotFoundException or EntryPointNotFoundException or
            COMException or InvalidCastException)
        {
            StopEngine();
            startFailure = error.Message;
        }
        if (movie != null) Open(movie);
        return new HandleRef(this, window);
    }

    protected override void DestroyWindowCore(HandleRef window)
    {
        StopEngine();
        DestroyWindow(window.Handle);
    }

    protected override void OnWindowPositionChanged(Rect bounds)
    {
        base.OnWindowPositionChanged(bounds);
        if (engine == null || !GetClientRect(Handle, out var area)) return;
        // The engine keeps drawing at the old size until told. Its result is ignored: it refuses
        // while no picture is loaded, and takes the window's size itself when one is.
        _ = engine.UpdateVideoStream(0, area, 0);
    }

    private void StartEngine(nint window)
    {
        MFStartup(MediaFoundationVersion, StartupLite);
        mediaFoundationStarted = true;
        MFCreateAttributes(out var attributes, 2);
        // The engine reports from its own threads; the player belongs to the UI thread.
        events = new EngineEvents((kind, code, result) =>
        {
            if (kind == ErrorEvent) Dispatcher.BeginInvoke(() => ReportEngineError(code, result));
        });
        attributes.SetUnknown(CallbackAttribute, events);
        attributes.SetUINT64(PlaybackWindowAttribute, (ulong)window);
        var factoryType = Type.GetTypeFromCLSID(MediaEngineFactoryClass, throwOnError: true)!;
        var factory = (IMFMediaEngineClassFactory)Activator.CreateInstance(factoryType)!;
        factory.CreateInstance(0, attributes, out engine);
        engine.SetAutoPlay(true);
    }

    private void StopEngine()
    {
        if (engine != null)
        {
            try { engine.Shutdown(); }
            catch (COMException) { /* the window is closing; there is nothing left to stop */ }
            Marshal.FinalReleaseComObject(engine);
            engine = null;
        }
        events = null;
        if (mediaFoundationStarted) MFShutdown();
        mediaFoundationStarted = false;
    }

    private void ReportEngineError(nint code, uint result)
    {
        // An error still queued when the window closed has nobody to tell.
        if (engine == null || movie == null) return;
        Failed?.Invoke(FailureText(movie, $"media error {code}, 0x{result:X8}"));
    }

    // Later, so a failure found while the window is being built is shown once it is up.
    private void ReportLater(string path, string details) =>
        Dispatcher.BeginInvoke(() => Failed?.Invoke(FailureText(path, details)));

    private void Run(Action action)
    {
        try { action(); }
        catch (COMException error) { ReportLater(movie ?? "", error.Message); }
    }

    private sealed class EngineEvents(Action<uint, nint, uint> received) : IMFMediaEngineNotify
    {
        public void EventNotify(uint kind, nint code, uint result) => received(kind, code, result);
    }

    [DllImport("mfplat.dll", PreserveSig = false)]
    private static extern void MFStartup(uint version, uint flags);

    [DllImport("mfplat.dll")]
    private static extern int MFShutdown();

    [DllImport("mfplat.dll", PreserveSig = false)]
    private static extern void MFCreateAttributes(out IMFAttributes attributes, uint initialSize);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern nint CreateWindowEx(int extendedStyle, string className, string name, int style,
        int x, int y, int width, int height, nint parent, nint menu, nint instance, nint parameter);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DestroyWindow(nint window);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetClientRect(nint window, out PixelRect area);

    private struct PixelRect
    {
        public int Left, Top, Right, Bottom;
    }

    // The interfaces below are declared from the Windows SDK (mfobjects.h, mfmediaengine.h).
    // COM calls a method by its position, so methods the launcher doesn't call are kept as
    // Unused… placeholders: never remove or reorder one.

    [ComImport, Guid("2cd2d921-c447-44a7-a13c-4adabfc247e3"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMFAttributes
    {
        void UnusedGetItem();
        void UnusedGetItemType();
        void UnusedCompareItem();
        void UnusedCompare();
        void UnusedGetUINT32();
        void UnusedGetUINT64();
        void UnusedGetDouble();
        void UnusedGetGUID();
        void UnusedGetStringLength();
        void UnusedGetString();
        void UnusedGetAllocatedString();
        void UnusedGetBlobSize();
        void UnusedGetBlob();
        void UnusedGetAllocatedBlob();
        void UnusedGetUnknown();
        void UnusedSetItem();
        void UnusedDeleteItem();
        void UnusedDeleteAllItems();
        void UnusedSetUINT32();
        void SetUINT64(in Guid key, ulong value);
        void UnusedSetDouble();
        void UnusedSetGUID();
        void UnusedSetString();
        void UnusedSetBlob();
        void SetUnknown(in Guid key, [MarshalAs(UnmanagedType.IUnknown)] object value);
    }

    [ComImport, Guid("4d645ace-26aa-4688-9be1-df3516990b93"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMFMediaEngineClassFactory
    {
        void CreateInstance(uint flags, IMFAttributes attributes, out IMFMediaEngineEx engine);
    }

    [ComImport, Guid("fee7c112-e776-42b5-9bbf-0048524e2bd5"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMFMediaEngineNotify
    {
        void EventNotify(uint kind, nint code, uint result);
    }

    // IMFMediaEngineEx, which starts with all of IMFMediaEngine's methods.
    [ComImport, Guid("83015ead-b1e6-40d0-a98a-37145ffe1ad1"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMFMediaEngineEx
    {
        void UnusedGetError();
        void UnusedSetErrorCode();
        void UnusedSetSourceElements();
        void SetSource([MarshalAs(UnmanagedType.BStr)] string url);
        void UnusedGetCurrentSource();
        void UnusedGetNetworkState();
        void UnusedGetPreload();
        void UnusedSetPreload();
        void UnusedGetBuffered();
        void UnusedLoad();
        void UnusedCanPlayType();
        void UnusedGetReadyState();
        void UnusedIsSeeking();
        void UnusedGetCurrentTime();
        void SetCurrentTime(double seconds);
        void UnusedGetStartTime();
        void UnusedGetDuration();
        void UnusedIsPaused();
        void UnusedGetDefaultPlaybackRate();
        void UnusedSetDefaultPlaybackRate();
        void UnusedGetPlaybackRate();
        void UnusedSetPlaybackRate();
        void UnusedGetPlayed();
        void UnusedGetSeekable();
        void UnusedIsEnded();
        void UnusedGetAutoPlay();
        void SetAutoPlay([MarshalAs(UnmanagedType.Bool)] bool autoPlay);
        void UnusedGetLoop();
        void UnusedSetLoop();
        void Play();
        void Pause();
        void UnusedGetMuted();
        void UnusedSetMuted();
        void UnusedGetVolume();
        void UnusedSetVolume();
        void UnusedHasVideo();
        void UnusedHasAudio();
        void UnusedGetNativeVideoSize();
        void UnusedGetVideoAspectRatio();
        void Shutdown();
        void UnusedTransferVideoFrame();
        void UnusedOnVideoStreamTick();
        void UnusedSetSourceFromByteStream();
        void UnusedGetStatistics();
        [PreserveSig]
        int UpdateVideoStream(nint source, in PixelRect destination, nint borderColor);
    }
}
