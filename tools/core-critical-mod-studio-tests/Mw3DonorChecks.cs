using System.IO;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

internal static class Mw3DonorChecks
{
    public static async Task<int> ProbeAsync()
    {
        if (!DonorImportFeature.Enabled) throw new Exception("Donor check requires the explicit child opt-in.");
        string folder = Path.Combine(Path.GetTempPath(), "Mw3DonorChecks-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(folder);
        try
        {
            string request = Path.Combine(folder, "read.json");
            // A project cannot select its executable. The native bridge validates
            // this closed request; argument construction still uses machine inputs.
            File.WriteAllText(request, """{"version":1,"runtime":"project-controlled.exe"}""");
            string runtime = Path.Combine(folder, "selected runtime.exe");
            string stock = Path.Combine(folder, "selected stock");
            var calls = new List<IReadOnlyList<string>>();
            var inputs = new LauncherInputs(new LauncherSettings(), stock, runtime);
            var cancellation = new CancellationTokenSource();
            var bridge = new BridgeClient("fixed bridge.py", (arguments, _, token) =>
            {
                if (token != cancellation.Token) throw new Exception("Cancellation was not forwarded.");
                calls.Add(arguments);
                return Task.FromResult(new JsonObject { ["ok"] = true });
            }, () => inputs);
            await bridge.ReadControllerAsync(request, cancellation.Token);
            var argv = calls.Single().ToArray();
            if (!argv.SequenceEqual(new[] { "-I", "-B", "fixed bridge.py", "mw3-read-controller",
                "--request", request, "--runtime", runtime, "--install", stock }))
                throw new Exception("Resolved runtime/stock paths were replaced or omitted.");
            foreach (var invalid in new[]
            {
                inputs with { RuntimeExecutable = "" }, inputs with { StockRoot = "" },
                inputs with { RuntimeExecutable = "relative.exe" }, inputs with { StockRoot = "relative" }
            })
            {
                inputs = invalid;
                bool refused = false;
                try { await bridge.ReadControllerAsync(request, cancellation.Token); }
                catch (InvalidOperationException) { refused = true; }
                catch (ArgumentException) { refused = true; }
                if (!refused || calls.Count != 1) throw new Exception("Invalid machine inputs reached the runner.");
            }
            Console.WriteLine("{\"ok\":true,\"checks\":5}");
            return 0;
        }
        finally { Directory.Delete(folder, recursive: true); }
    }

    public static async Task RunAsync()
    {
        var executable = Environment.ProcessPath ?? throw new Exception("Missing check executable.");
        var result = await new ContentToolClient(executable).RunAsync(["--mw3-donor-check"],
            timeout: TimeSpan.FromSeconds(15), environment: new Dictionary<string, string?>
            { [DonorImportFeature.EnvironmentVariable] = "1" });
        if (result["checks"]?.GetValue<int>() != 5) throw new Exception("MW3 donor cases did not execute.");
    }
}
