#nullable enable
using System.Buffers.Binary;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Reflection;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;

/// <summary>The SERVERS page: the public list, asking a server, saved servers and the page itself.</summary>
internal static class ServerBrowserChecks
{
    private static readonly string FirstId = new('a', 32);
    private static readonly string SecondId = new('b', 32);
    private static readonly string FullId = new('c', 32);

    private static void Check(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    public static async Task Run()
    {
        CheckOwnVersion();
        CheckAddresses();
        CheckFilter();
        CheckAnswers();
        CheckSavedServers();
        await CheckListAsync();
        await CheckProbeAsync();
        Console.WriteLine("Server browser checks passed.");
    }

    // The launcher warns about servers of another version, so it must know its own game's.
    private static void CheckOwnVersion()
    {
        var source = Path.Combine(RepositoryRoot.Find(), "runtime", "mw3-re", "src");
        string Value(string file, string name) => Regex.Match(
            File.ReadAllText(Path.Combine(source, file)), $@"constexpr uint32_t {name} = (\w+);").Groups[1].Value;
        Check(Value("frontend/sdl/net_enet.cpp", "kProtocol") == GameServerInfo.OwnProtocol.ToString(),
            "The launcher and the game have different network protocols");
        Check(Value("mech3/mp_version.h", "kGameVersion") == $"0x{GameServerInfo.OwnGameVersion:x}",
            "The launcher and the game have different game versions");
        Check(new GameServerInfo { Id = "", Protocol = GameServerInfo.OwnProtocol, GameVersion = GameServerInfo.OwnGameVersion }
            .Version == GameServerInfo.OwnVersion, "The launcher shows a wrong version of its own");
    }

    private static void CheckAddresses()
    {
        foreach (var (typed, expected) in new (string, string?)[]
        {
            ("192.0.2.1", "192.0.2.1:27930"), (" Example.COM:27940 ", "example.com:27940"),
            ("192.0.2.1:1", "192.0.2.1:1"), ("", null), (":27930", null), ("192.0.2.1:", null),
            ("192.0.2.1:0", null), ("192.0.2.1:65536", null), ("192.0.2.1:+5", null), ("192.0.2", null),
            ("::1", null), ("a b", null), ("http://example.com", null), ("192.0.2.256", null), ("-x", null),
            (new string('a', 254), null)
        })
            Check(ServerAddress.Normalize(typed) == expected, $"Address '{typed}' became '{ServerAddress.Normalize(typed)}'");
    }

    private static void CheckFilter()
    {
        GameServerInfo Server(string name, int players, int? estimated = null, int? measured = null,
            bool isFavourite = false, string map = "") => new()
        {
            Id = name, Name = name, Players = players, MaxPlayers = 8, EstimatedPing = estimated,
            MeasuredPing = measured, IsFavourite = isFavourite, Map = map
        };
        GameServerInfo[] servers =
        [
            Server("Empty", 0, estimated: 20), Server("Full", 8, estimated: 90),
            Server("Busy", 3, estimated: 10, measured: 50, map: "Lake Bed"), Server("Mine", 0, isFavourite: true)
        ];
        string Names(ServerFilter filter) => string.Join(",", filter.Apply(servers).Select(server => server.Name));
        Check(Names(new()) == "Mine,Full,Busy,Empty", "Wrong usual order: " + Names(new()));
        Check(Names(new() { Sort = ServerSort.Ping }) == "Mine,Empty,Busy,Full", "Wrong order by ping");
        Check(Names(new() { Sort = ServerSort.Name, IsReversed = true }) == "Mine,Full,Empty,Busy", "Wrong reversed order");
        Check(Names(new() { HideFull = true, HideEmpty = true }) == "Busy", "Hiding full and empty servers failed");
        Check(Names(new() { Search = " lake " }) == "Busy", "Searching for a map failed");
        Check(Names(new() { Search = "FUL" }) == "Full", "Searching for a name failed");
    }

    private static byte[] Answer(string name, uint players = 2, uint maxPlayers = 8, uint protocol = 2)
    {
        var text = Encoding.UTF8.GetBytes(name);
        var data = new byte[15 + text.Length + 24];
        "MW3R!"u8.CopyTo(data);
        BinaryPrimitives.WriteUInt32LittleEndian(data.AsSpan(5), protocol);
        BinaryPrimitives.WriteUInt16LittleEndian(data.AsSpan(9), 27930);
        BinaryPrimitives.WriteUInt32LittleEndian(data.AsSpan(11), (uint)text.Length);
        text.CopyTo(data, 15);
        uint[] numbers = [players, maxPlayers, 0, 0x28, 0, 0];
        for (var index = 0; index < numbers.Length; index++)
            BinaryPrimitives.WriteUInt32LittleEndian(data.AsSpan(15 + text.Length + index * 4), numbers[index]);
        return data;
    }

    private static void CheckAnswers()
    {
        var good = Answer("Ünïcode \u202e\u0007server");
        Check(ServerProbe.Read(good, 12) == new ServerAnswer("Ünïcode server", 2, 8, 2, 0x28, 12),
            "A server's answer was read wrongly");
        for (var size = 0; size < good.Length; size++)
            Check(ServerProbe.Read(good.AsSpan(0, size), 1) == null, $"An answer cut at {size} was taken");
        var longName = (byte[])good.Clone();
        longName.AsSpan(11, 4).Fill(0xff);
        Check(ServerProbe.Read(longName, 1) == null, "An answer with a wrong length was taken");
        Check(ServerProbe.Read(Answer("x", players: 9), 1) == null, "More players than places were taken");
        Check(ServerProbe.Read(Answer("x", players: 0, maxPlayers: 0), 1) == null, "A server without places was taken");
        Check(ServerProbe.Read(Answer("x", protocol: 0), 1) == null, "A server without a protocol was taken");
    }

    private static void CheckSavedServers()
    {
        var root = Directory.CreateTempSubdirectory("Servers-");
        try
        {
            var saved = new SavedServers(root.FullName);
            saved.SetFavourite(FirstId, true);
            saved.Add("192.0.2.1:27930", "Mine");
            saved.SetFavourite("192.0.2.1:27930", true);
            saved.Add("example.com:1", "Gone");
            saved.Remove("example.com:1");
            var again = new SavedServers(root.FullName);
            Check(again.IsFavourite(FirstId) && !again.IsFavourite(SecondId), "A favourite was lost");
            Check(again.Added.Single() is { Key: "192.0.2.1:27930", Value: "Mine" }, "An added server was lost");
            again.Remove("192.0.2.1:27930");
            Check(!new SavedServers(root.FullName).IsFavourite("192.0.2.1:27930"), "A removed server stayed a favourite");
            // A folder in the way of the new file makes saving fail.
            var inTheWay = Directory.CreateDirectory(Path.Combine(root.FullName, "servers.json.new"));
            foreach (var change in new Action[]
                { () => again.SetFavourite(SecondId, true), () => again.Add("192.0.2.9:1"), () => again.Remove(FirstId) })
            {
                var hasFailed = false;
                try { change(); }
                catch (Exception error) when (error is IOException or UnauthorizedAccessException) { hasFailed = true; }
                Check(hasFailed && again.IsFavourite(FirstId) && !again.IsFavourite(SecondId) && again.Added.Count == 0,
                    "A change that wasn't saved stayed");
            }
            inTheWay.Delete();
            foreach (var damaged in new[] { "", "{", "null", "[]", """{"favourites":[null],"added":{"no address":"x"}}""" })
            {
                File.WriteAllText(Path.Combine(root.FullName, "servers.json"), damaged);
                Check(new SavedServers(root.FullName).Added.Count == 0, "A damaged file gave servers");
            }
        }
        finally { root.Delete(recursive: true); }
    }

    /// <summary>Stands in for the website.</summary>
    private sealed class FakeSite(Func<HttpRequestMessage, (HttpStatusCode, string)> answer,
        string charset = "utf-8") : HttpMessageHandler
    {
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellation)
        {
            var (status, body) = answer(request);
            var content = new StringContent(body, Encoding.UTF8, "application/json");
            content.Headers.ContentType!.CharSet = charset;
            return Task.FromResult(new HttpResponseMessage(status) { Content = content });
        }
    }

    private static ServerListClient ClientFor(Func<HttpRequestMessage, (HttpStatusCode, string)> answer) =>
        new(new HttpClient(new FakeSite(answer)));

    private static object Entry(string id, string name, int players = 3, int? ping = 45, int protocol = 2,
        int maxPlayers = 8, string map = "Beachhead", string state = "playing") => new
    {
        id, name, protocol, game_version = 40, players, max_players = maxPlayers, map, state, ping_estimate_ms = ping
    };

    private static string ListOf(params object?[] servers) => JsonSerializer.Serialize(new { format = 1, servers });

    private static async Task CheckListAsync()
    {
        var text = ListOf(Entry(FirstId, "One\u202e"), Entry(SecondId, "Two", ping: null), Entry("../x", "Bad id"),
            Entry(FullId, "\u200b"), Entry(FullId, "Bad count", players: 9), Entry(FirstId, "Twice"),
            Entry(new string('d', 32), "No protocol", protocol: 0), null);
        var servers = await ClientFor(_ => (HttpStatusCode.OK, text)).GetServersAsync(default);
        Check(servers.Count == 2 && servers[0].Name == "One" && servers[0].EstimatedPing == 45 &&
            servers[0].GameVersion == 0x28 && servers[1].EstimatedPing == null, "The list was read wrongly");

        foreach (var wrong in new[] { "", "<html>", "null", "{}", """{"format":2,"servers":[]}""" })
            await CheckFailsAsync<InvalidDataException>(() =>
                ClientFor(_ => (HttpStatusCode.OK, wrong)).GetServersAsync(default), "A wrong list was taken: " + wrong);
        await CheckFailsAsync<InvalidDataException>(() => new ServerListClient(new HttpClient(new FakeSite(
            _ => (HttpStatusCode.OK, text), "unknown"))).GetServersAsync(default), "An unknown encoding was taken");
        await CheckFailsAsync<HttpRequestException>(() =>
            ClientFor(_ => (HttpStatusCode.ServiceUnavailable, "{}")).GetServersAsync(default), "An error was taken for a list");

        HttpRequestMessage? asked = null;
        var address = await ClientFor(request =>
        {
            asked = request;
            return (HttpStatusCode.OK, """{"address":"192.0.2.5","port":27931}""");
        }).FindAddressAsync(FirstId, default);
        Check(asked!.Method == HttpMethod.Post && asked.RequestUri!.AbsolutePath == $"/api/servers/{FirstId}/address",
            "The address was asked for wrongly");
        Check(address!.ToString() == "192.0.2.5:27931", "The address was read wrongly");
        Check(await ClientFor(_ => (HttpStatusCode.NotFound, "{}")).FindAddressAsync(FirstId, default) == null,
            "A server that is gone has an address");
        foreach (var wrong in new[] { """{"address":"::1","port":1}""", """{"address":"x","port":1}""", """{"address":"192.0.2.5","port":0}""" })
            await CheckFailsAsync<InvalidDataException>(() =>
                ClientFor(_ => (HttpStatusCode.OK, wrong)).FindAddressAsync(FirstId, default), "A wrong address was taken");
    }

    private static async Task CheckFailsAsync<T>(Func<Task> action, string message) where T : Exception
    {
        try { await action(); }
        catch (T) { return; }
        throw new Exception(message);
    }

    /// <summary>Stands in for a game server.</summary>
    private sealed class FakeServer : IDisposable
    {
        private readonly UdpClient _socket = new(new IPEndPoint(IPAddress.Loopback, 0));
        public IPEndPoint Address => (IPEndPoint)_socket.Client.LocalEndPoint!;
        public int Questions { get; private set; }
        public volatile bool IsSilent;

        public FakeServer(byte[] answer) => _ = Task.Run(async () =>
        {
            try
            {
                while (true)
                {
                    var question = await _socket.ReceiveAsync();
                    if (question.Buffer.Length < 128 || !question.Buffer.AsSpan().StartsWith("MW3R?"u8)) continue;
                    Questions++;
                    if (IsSilent) continue;
                    await _socket.SendAsync(answer, question.RemoteEndPoint);
                }
            }
            catch (Exception error) when (error is ObjectDisposedException or SocketException) { }
        });

        public void Dispose() => _socket.Dispose();
    }

    private static async Task CheckProbeAsync()
    {
        using (var server = new FakeServer(Answer("Test")))
        {
            var answer = await ServerProbe.AskAsync(server.Address, default);
            Check(answer is { Name: "Test", Players: 2, Ping: >= 0 and < 500 }, "A server was asked wrongly: " + answer);
            Check(server.Questions == 3, "The server was asked too often: " + server.Questions);
        }
        IPEndPoint nobody;
        using (var closed = new FakeServer([])) nobody = closed.Address;
        Check(await ServerProbe.AskAsync(nobody, default) == null, "Nobody gave an answer");
        using var stranger = new FakeServer("something else"u8.ToArray());
        Check(await ServerProbe.AskAsync(stranger.Address, default) == null, "A stranger was taken for a game server");
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        await CheckFailsAsync<OperationCanceledException>(() => ServerProbe.AskAsync(nobody, cancelled.Token),
            "A question went on after its end");
    }

    /// <summary>A manual check with a real list, server and game. See Program.cs.</summary>
    public static async Task JoinAsync(Uri list, string name, string launcherDirectory, string dataRoot,
        string[] gameArguments)
    {
        var client = new ServerListClient(endpoint: list);
        var server = (await client.GetServersAsync(default)).Single(one => one.Name == name);
        Console.WriteLine($"Listed: {server.Players}/{server.MaxPlayers}, {server.Map}, {server.State}, " +
            $"about {server.EstimatedPing} ms");
        var address = await client.FindAddressAsync(server.Id, default) ?? throw new Exception("The server is gone");
        Console.WriteLine("Answer: " + await ServerProbe.AskAsync(address, default));

        var settings = new SettingsManager(launcherDirectory, dataRoot).Current;
        var packLibrary = PackLibrary.Resolve(settings, dataRoot);
        var packs = new PackManager(dataRoot, packLibraryRoot: packLibrary.Root);
        packs.RefreshPacks(settings.ActivePacks);
        var runner = new NativeGameRunner(launcherDirectory, dataRoot);
        var process = runner.Launch(settings, packs.GetActivePackDirectories(), Console.WriteLine,
            [.. ServersPanel.JoinArguments(address), .. gameArguments]);
        Console.WriteLine($"Ended with {await runner.LastSessionCompletion!}, log {runner.LastLogPath}");
    }

    // --- The page, in the real launcher window

    public static void ExecuteUi(App app, string dataRoot, string? captureFolder) => app.Dispatcher.Invoke(() =>
    {
        using var listed = new FakeServer(Answer("Core Critical 1", players: 4));
        using var added = new FakeServer(Answer("Friends only", players: 1));
        var hasList = true;
        var client = ClientFor(request => !hasList ? (HttpStatusCode.ServiceUnavailable, "{}")
            : request.Method == HttpMethod.Get
                ? (HttpStatusCode.OK, ListOf(Entry(FirstId, "Core Critical 1"),
                    Entry(SecondId, "Far away", players: 0, ping: 180, map: "Lake Bed", state: "waiting"),
                    Entry(FullId, "Popular", players: 8, ping: null, state: "lobby", protocol: 3)))
                : request.RequestUri!.AbsolutePath.Contains(FirstId)
                    ? (HttpStatusCode.OK, JsonSerializer.Serialize(new { address = "127.0.0.1", port = listed.Address.Port }))
                    : (HttpStatusCode.NotFound, "{}"));
        IPEndPoint? joined = null;
        string? refusal = null;
        var window = OpenPage(dataRoot, client, address => { joined = address; return refusal; });
        try
        {
            var panel = (ServersPanel)window.FindName("Servers");
            T Find<T>(string name) => (T)panel.FindName(name);
            var list = Find<ListBox>("ListServers");
            string Names() => string.Join(",", list.Items.Cast<ServerRow>().Select(row => row.Name));
            void Click(string name) => Find<Button>(name).RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
            void Select(string id) => list.SelectedItem = list.Items.Cast<ServerRow>().Single(row => row.Id == id);
            string State() => Find<TextBlock>("TxtSelectedState").Text;
            void Save(string name) { if (captureFolder != null) Capture(window, Path.Combine(captureFolder, name)); }

            WaitFor(() => Names() == "Popular,Core Critical 1,Far away", () => "The servers didn't show: " + Names());
            Check(((ServerRow)list.Items[1]).Ping == "about 45 ms", "The estimated ping isn't shown");
            Check(((ServerRow)list.Items[0]).State == "Needs version 3.40", "Another version isn't shown");
            Check(!Find<Button>("BtnJoin").IsEnabled, "One can join without a server");

            Select(FirstId);
            WaitFor(() => State().StartsWith("Ping "), () => "The ping wasn't measured: " + State());
            Check(Find<Button>("BtnJoin").IsEnabled, "One cannot join");
            Check(list.SelectedItem is ServerRow { Players: "4 / 8" } row && !row.Ping.StartsWith("about"),
                "The server's own answer isn't shown");
            Save("selected.png");
            Click("BtnFavourite");
            Check(((ServerRow)list.Items[0]).Id == FirstId && list.SelectedIndex == 0, "The favourite isn't on top");
            Click("BtnJoin");
            Check(joined!.Equals(listed.Address), "The wrong server was joined");
            refusal = "The game is already running.";
            Click("BtnJoin");
            Check(State() == refusal, "The reason for not joining isn't shown");

            Select(SecondId);
            WaitFor(() => State().StartsWith("Not reachable"), () => "An unreachable server: " + State());
            Check(!Find<Button>("BtnJoin").IsEnabled, "One can join an unreachable server");

            Find<TextBox>("TxtAddress").Text = "nonsense:nonsense";
            Click("BtnAdd");
            Check(Find<TextBlock>("TxtAddResult").Text.StartsWith("Type an address"), "A wrong address was taken");
            Find<TextBox>("TxtAddress").Text = added.Address.ToString();
            Click("BtnAdd");
            WaitFor(() => Names().Contains("Friends only") && State().StartsWith("Ping "), () => "The server wasn't added: " + Names() + State());
            Check(Find<Button>("BtnRemove").IsVisible, "An added server cannot be removed");
            Save("added.png");

            // It is switched off, and comes back while it is still selected.
            var refresh = typeof(ServersPanel).GetMethod("RefreshAsync", BindingFlags.Instance | BindingFlags.NonPublic)!;
            added.IsSilent = true;
            Click("BtnRefresh");
            WaitFor(() => State().StartsWith("Not reachable"), () => "A server that is off: " + State());
            WaitFor(() => Find<Button>("BtnRefresh").IsEnabled, () => "Refreshing didn't end");
            added.IsSilent = false;
            refresh.Invoke(panel, null); // As the timer does.
            WaitFor(() => State().StartsWith("Ping ") && Find<Button>("BtnJoin").IsEnabled,
                () => "A server that is back: " + State());

            Find<TextBox>("TxtSearch").Text = "nobody";
            Check(list.Items.Count == 0 && Find<TextBlock>("TxtEmpty").Text.Length > 0, "The search doesn't work");
            Save("nothing-found.png");
            Find<TextBox>("TxtSearch").Text = "";
            CheckShowsNoAddress(window, listed.Address, added.Address);

            // What was there stays when the list fails.
            hasList = false;
            Click("BtnRefresh");
            WaitFor(() => Find<Button>("BtnRefresh").IsEnabled, () => "Refreshing didn't end");
            Check(list.Items.Count == 4, "The servers vanished with the list");

            window.Width = window.MinWidth;
            window.Height = window.MinHeight;
            window.UpdateLayout();
            Save("small.png");
        }
        finally { window.Close(); }

        CheckOtherVersion(Path.Combine(dataRoot, "version"));

        // Favourites and added servers are there again, also without the list.
        window = OpenPage(dataRoot, client, _ => null);
        try
        {
            var list = (ListBox)((ServersPanel)window.FindName("Servers")).FindName("ListServers");
            WaitFor(() => list.Items.Count == 1 && ((ServerRow)list.Items[0]) is { Name: "Friends only", State: "Running" },
                () => "The added server is gone");
            hasList = true;
            ((Button)((ServersPanel)window.FindName("Servers")).FindName("BtnRefresh"))
                .RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
            WaitFor(() => list.Items.Count == 4, () => "The list didn't come back");
            Check(list.Items.Cast<ServerRow>().Single(row => row.Star.Length > 0).Id == FirstId, "The favourite is lost");
            hasList = false;
        }
        finally { window.Close(); }
        window = OpenPage(Path.Combine(dataRoot, "other"), client, _ => null);
        try
        {
            var empty = (TextBlock)((ServersPanel)window.FindName("Servers")).FindName("TxtEmpty");
            WaitFor(() => empty.Text.Contains("cannot be reached"), () => "No word about the failed list: " + empty.Text);
            if (captureFolder != null) Capture(window, Path.Combine(captureFolder, "no-list.png"));
        }
        finally { window.Close(); }
        Console.WriteLine("Server page WPF checks passed.");
    }, DispatcherPriority.Normal);

    // The list may be a minute old, so what the server itself says counts.
    private static void CheckOtherVersion(string dataRoot)
    {
        using var server = new FakeServer(Answer("Updated", protocol: 3));
        var client = ClientFor(request => (HttpStatusCode.OK, request.Method == HttpMethod.Get
            ? ListOf(Entry(FirstId, "Updated"))
            : JsonSerializer.Serialize(new { address = "127.0.0.1", port = server.Address.Port })));
        var window = OpenPage(dataRoot, client, _ => null);
        try
        {
            var panel = (ServersPanel)window.FindName("Servers");
            var list = (ListBox)panel.FindName("ListServers");
            var state = (TextBlock)panel.FindName("TxtSelectedState");
            WaitFor(() => list.Items.Count == 1, () => "The server didn't show");
            list.SelectedIndex = 0;
            WaitFor(() => state.Text.StartsWith("Needs another version of the game: 3.40."), () => "Another version: " + state.Text);
            Check(!((Button)panel.FindName("BtnJoin")).IsEnabled, "One can join another version");
        }
        finally { window.Close(); }
    }

    private static void CheckShowsNoAddress(DependencyObject page, params IPEndPoint[] addresses)
    {
        foreach (var text in TextsIn(page))
            Check(addresses.All(address => !text.Contains(address.Address.ToString()) && !text.Contains(address.Port.ToString())),
                "The page shows an address: " + text);
    }

    private static IEnumerable<string> TextsIn(DependencyObject parent)
    {
        for (var index = 0; index < VisualTreeHelper.GetChildrenCount(parent); index++)
        {
            var child = VisualTreeHelper.GetChild(parent, index);
            if (child is TextBlock { IsVisible: true } block) yield return block.Text;
            if (child is TextBox { IsVisible: true } box) yield return box.Text;
            if (child is FrameworkElement { ToolTip: string tip }) yield return tip;
            foreach (var text in TextsIn(child)) yield return text;
        }
    }

    private static MainWindow OpenPage(string dataRoot, ServerListClient client, Func<IPEndPoint, string?> join)
    {
        var window = new MainWindow(dataRoot)
        {
            ShowActivated = false, ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.Manual, Left = -10000
        };
        // Leave out startup networking, game discovery and setup dialogs.
        var startup = typeof(MainWindow).GetMethod("MainWindow_Loaded", BindingFlags.Instance | BindingFlags.NonPublic)!;
        window.Loaded -= startup.CreateDelegate<RoutedEventHandler>(window);
        ((ServersPanel)window.FindName("Servers")).Connect(dataRoot, join, client);
        window.Show();
        ((RadioButton)window.FindName("TabServers")).IsChecked = true;
        window.UpdateLayout();
        return window;
    }

    private static void WaitFor(Func<bool> condition, Func<string> failure)
    {
        var deadline = DateTime.UtcNow.AddSeconds(15);
        while (!condition())
        {
            if (DateTime.UtcNow > deadline) throw new Exception(failure());
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, () => frame.Continue = false);
            Dispatcher.PushFrame(frame);
            Thread.Sleep(5);
        }
    }

    private static void Capture(Window window, string path)
    {
        window.UpdateLayout();
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var image = new RenderTargetBitmap((int)window.ActualWidth, (int)window.ActualHeight, 96, 96, PixelFormats.Pbgra32);
        image.Render(window);
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(image));
        using var file = File.Create(path);
        encoder.Save(file);
    }
}
