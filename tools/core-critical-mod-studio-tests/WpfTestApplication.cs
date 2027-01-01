using System.Windows;
using System.Windows.Threading;

// WPF allows one Application per process and ties every window to the thread that made it.
// All window checks therefore share this application and its one running dispatcher.
internal sealed class WpfTestApplication
{
    private static readonly TimeSpan StartOrStopTimeout = TimeSpan.FromSeconds(20);

    private readonly Thread thread;
    private readonly TaskCompletionSource<Application> started =
        new(TaskCreationOptions.RunContinuationsAsynchronously);
    // Each check gets a new one, so that one check's error doesn't fail the checks after it.
    private volatile TaskCompletionSource<Exception> unhandledFailure =
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private WpfTestApplication()
    {
        // A background thread cannot keep the process alive if a check hangs.
        thread = new Thread(RunApplication) { IsBackground = true, Name = "Mod Studio WPF checks" };
        thread.SetApartmentState(ApartmentState.STA);
    }

    public static async Task<WpfTestApplication> StartAsync()
    {
        var host = new WpfTestApplication();
        host.thread.Start();
        await host.started.Task.WaitAsync(StartOrStopTimeout);
        return host;
    }

    // Runs one check on the WPF thread, awaits its continuations there and requires it to
    // close its windows, so checks cannot affect each other.
    public async Task RunAsync(string name, Func<Application, Task> check, TimeSpan timeout)
    {
        var application = await started.Task;
        var dispatcher = application.Dispatcher;
        unhandledFailure = new(TaskCreationOptions.RunContinuationsAsynchronously);
        // A check that failed earlier can have left windows, which aren't this check's fault.
        int windowsBefore = await dispatcher.InvokeAsync(() => application.Windows.Count)
            .Task.WaitAsync(timeout);
        Task running = dispatcher.InvokeAsync(() => check(application)).Task.Unwrap();
        Task finished;
        try
        {
            finished = await Task.WhenAny(running, unhandledFailure.Task).WaitAsync(timeout);
        }
        catch (TimeoutException error)
        {
            throw new TimeoutException($"{name} did not finish in {timeout.TotalSeconds:0} seconds.", error);
        }
        if (finished == running) await running;

        // Let callbacks the check queued run now, while a failure can still be tied to it.
        await dispatcher.InvokeAsync(() => { }, DispatcherPriority.ApplicationIdle)
            .Task.WaitAsync(timeout);
        if (unhandledFailure.Task.IsCompleted)
            throw new Exception($"{name} raised an unhandled WPF error.", await unhandledFailure.Task);
        int openWindows = await dispatcher.InvokeAsync(() => application.Windows.Count);
        if (openWindows > windowsBefore)
            throw new Exception($"{name} left {openWindows - windowsBefore} window(s) open.");
    }

    public void Shutdown()
    {
        var application = started.Task.GetAwaiter().GetResult();
        application.Dispatcher.BeginInvoke(new Action(application.Shutdown));
        if (!thread.Join(StartOrStopTimeout))
            throw new TimeoutException("The WPF check application did not shut down.");
    }

    private void RunApplication()
    {
        try
        {
            var application = new CoreCriticalModStudio.App(showMainWindow: false)
            {
                // Closing a check's last window must not stop the application.
                ShutdownMode = ShutdownMode.OnExplicitShutdown
            };
            application.InitializeComponent();
            application.DispatcherUnhandledException += (_, failure) =>
            {
                failure.Handled = true;
                unhandledFailure.TrySetResult(failure.Exception);
            };
            application.Startup += (_, _) => started.TrySetResult(application);
            application.Run();
        }
        catch (Exception error)
        {
            started.TrySetException(error);
            unhandledFailure.TrySetResult(error);
        }
    }
}
