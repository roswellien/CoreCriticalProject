using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;

namespace MW3RemasterLauncher;

/// <summary>
/// Plays a local movie file through Windows' Media Foundation, as the game does.
/// WPF's own MediaElement needs the old Windows Media Player, which some Windows installs
/// don't have (#1304). The picture is drawn into a child window, fitted with black bars.
/// </summary>
public class MoviePlayer : HwndHost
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

    private nint window;
    private string? movie;
    // Each opened movie gets an engine of its own, so an error that arrives late still belongs to
    // the movie it came from.
    private IMFMediaEngineEx? engine;
    private int openCount; // tells the current movie's errors from an earlier one's
    private bool mediaFoundationStarted;
    private bool failed; // the current movie; its engine has been stopped

    /// <summary>Loads the movie and starts playing it, now or once the window is up.</summary>
    public void Open(string path)
    {
        movie = path;
        failed = false;
        openCount++;
        if (window == 0) return;
        StopEngine();
        try
        {
            StartEngine(window);
        }
        // A Windows without Media Foundation fails in many ways, each its own exception type: no
        // mfplat.dll, "not implemented" (Windows N), a class whose file is gone. None of them may
        // stop the window, so all are caught and told to the user.
        catch (Exception error)
        {
            Fail(EngineStartFailureText(path, error.Message));
            return;
        }
        Run(() => engine?.SetSource(path));
    }

    public void Play()
    {
        if (failed) OpenAgain();
        else Run(() => engine?.Play());
    }

    public void Pause() => Run(() => engine?.Pause());

    public void Restart()
    {
        if (failed)
        {
            OpenAgain();
            return;
        }
        Run(() =>
        {
            engine?.SetCurrentTime(0);
            engine?.Play();
        });
    }

    // Lets the user try again, for example once a file in use is free.
    private void OpenAgain()
    {
        if (movie != null) Open(movie);
    }

    /// <summary>For the user: Media Foundation itself did not start.</summary>
    private static string EngineStartFailureText(string path, string details) =>
        "Windows could not start its built-in video support (Media Foundation). Stripped-down copies " +
        "of Windows and Windows N leave it out. On Windows N, add the Media Feature Pack in " +
        "Windows' optional features.\n\n" + OtherPlayerText(path, details);

    /// <summary>For the user: Windows tried this movie and reported <paramref name="result"/>.</summary>
    private static string MovieFailureText(string path, nint code, uint result)
    {
        var details = $"media error {code}, 0x{result:X8}";
        // Windows' errors for a file or folder not found, no access, and a file in use or locked.
        var fileCannotBeRead = result is 0x80070002 or 0x80070003 or 0x80070005 or 0x80070020 or 0x80070021;
        if (fileCannotBeRead)
            return "Windows could not open this movie's file. It may be missing, in use by another " +
                "program, or blocked by its permissions.\n\n" + path + "\n\nDetails: " + details;
        return "Windows could not play this movie. The file may be damaged, or this copy of Windows " +
            "may lack H.264 and AAC support, as stripped-down copies and Windows N do. On Windows N, " +
            "add the Media Feature Pack in Windows' optional features.\n\n" +
            OtherPlayerText(path, details);
    }

    private static string OtherPlayerText(string path, string details) =>
        "The movie is an MP4 file, so another video player may play it:\n" + path +
        "\n\nDetails: " + details;

    protected override HandleRef BuildWindowCore(HandleRef parent)
    {
        window = CreateWindowEx(0, "static", "", ChildVisibleBlack, 0, 0, 1, 1, parent.Handle, 0, 0, 0);
        if (window == 0) throw new System.ComponentModel.Win32Exception();
        if (movie != null) Open(movie);
        return new HandleRef(this, window);
    }

    protected override void DestroyWindowCore(HandleRef built)
    {
        window = 0;
        openCount++; // nobody is left to tell of an error still on its way
        StopEngine();
        DestroyWindow(built.Handle);
    }

    protected override void OnWindowPositionChanged(Rect bounds)
    {
        base.OnWindowPositionChanged(bounds);
        if (engine == null || !GetClientRect(window, out var area)) return;
        // The engine keeps drawing at the old size until told. Its result is ignored: it refuses
        // while no picture is loaded, and takes the window's size itself when one is.
        _ = engine.UpdateVideoStream(0, area, 0);
    }

    /// <summary>Creates the engine that draws into <paramref name="target"/>; throws when Windows can't.</summary>
    protected virtual void StartEngine(nint target)
    {
        MFStartup(MediaFoundationVersion, StartupLite);
        mediaFoundationStarted = true;
        MFCreateAttributes(out var attributes, 2);
        attributes.SetUnknown(CallbackAttribute, new EngineEvents(this));
        attributes.SetUINT64(PlaybackWindowAttribute, (ulong)target);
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
            catch (Exception) { /* it is given up in any case */ }
            Marshal.FinalReleaseComObject(engine);
            engine = null;
        }
        if (mediaFoundationStarted) MFShutdown();
        mediaFoundationStarted = false;
    }

    private void EngineFailed(int failedOpen, string message)
    {
        var alreadyTold = failed;
        if (failedOpen == openCount && !alreadyTold) Fail(message);
    }

    // Stops the current movie and tells the user why.
    private void Fail(string message)
    {
        failed = true;
        StopEngine();
        // Later, so a failure found while the window is being built is shown once it is up.
        var failedOpen = openCount;
        Dispatcher.BeginInvoke(() =>
        {
            if (failedOpen == openCount) Failed?.Invoke(message);
        });
    }

    private void Run(Action action)
    {
        if (engine == null || movie == null) return;
        try { action(); }
        catch (Exception error)
        {
            Fail(MovieFailureText(movie, 0, (uint)error.HResult));
        }
    }

    // Created for one opened movie. The engine calls it on its own threads; the player belongs to
    // the UI thread.
    private sealed class EngineEvents(MoviePlayer player) : IMFMediaEngineNotify
    {
        private readonly string movie = player.movie!;
        private readonly int open = player.openCount;

        public void EventNotify(uint kind, nint code, uint result)
        {
            if (kind != ErrorEvent) return;
            player.Dispatcher.BeginInvoke(
                () => player.EngineFailed(open, MovieFailureText(movie, code, result)));
        }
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
