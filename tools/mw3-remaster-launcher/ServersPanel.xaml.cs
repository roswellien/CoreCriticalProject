using System.Collections.ObjectModel;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Sockets;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>One line of the list, as text. Equal rows look the same.</summary>
public sealed record ServerRow(string Id, string Star, string Name, string Map, string Players, string State, string Ping)
{
    public string Description =>
        $"{(Star.Length > 0 ? "Favourite: " : "")}{Name}, {Map}, {Players} players, {State}, {Ping}";
}

/// <summary>
/// The dedicated servers that players can join: those of the public list and those the player
/// added. Servers go by their names here. Their addresses are never shown or logged, not even
/// in error messages.
/// </summary>
public partial class ServersPanel : UserControl
{
    private static readonly TimeSpan RefreshInterval = TimeSpan.FromSeconds(30);
    // Whoever walks through the list with the arrow keys does not want to know each address.
    private static readonly TimeSpan SelectionSettles = TimeSpan.FromMilliseconds(300);
    private static readonly TimeSpan AddressIsGoodFor = TimeSpan.FromMinutes(5);

    private const string NotReachable =
        "Not reachable. The server is off, or its network does not let players in.";

    private readonly ObservableCollection<ServerRow> _rows = [];
    private readonly DispatcherTimer _refreshTimer;
    private readonly Dictionary<string, (IPEndPoint Address, DateTime FoundAt)> _addresses = [];
    private readonly Dictionary<string, ServerAnswer> _answers = [];
    private ServerListClient _client = new();
    private SavedServers? _saved;
    private Func<IPEndPoint, string?>? _join;
    private IReadOnlyList<GameServerInfo> _listed = [];
    private ServerFilter _filter = new();
    private CancellationTokenSource? _visit; // one stay on the page
    private CancellationTokenSource? _selection;
    private string? _selectedId;
    private string _selectedState = "";
    private bool _isAsking;
    private bool _isRefreshing;
    private bool _isFilling;
    private bool _hasList;
    private string _listProblem = "";

    public ServersPanel()
    {
        InitializeComponent();
        ListServers.ItemsSource = _rows;
        ShowSortOrder();
        ShowSelected();
        _refreshTimer = new DispatcherTimer { Interval = RefreshInterval };
        _refreshTimer.Tick += async (_, _) => await RefreshAsync();
        IsVisibleChanged += async (_, _) =>
        {
            if (IsVisible) await StartVisitAsync();
            else EndVisit();
        };
    }

    /// <summary>Call before the panel is first shown.</summary>
    /// <param name="join">Starts the game for a server. Returns why not, or null if it does.</param>
    public void Connect(string dataRoot, Func<IPEndPoint, string?> join, ServerListClient? client = null)
    {
        _saved = new SavedServers(dataRoot);
        _join = join;
        _client = client ?? _client;
    }

    /// <summary>
    /// Lets the game open its multiplayer screen with this server in the list of games. It shows
    /// the server's name there and no address. As after the game's own restarts, it leaves out the
    /// intro, which nobody wants to watch while a round is waiting.
    /// </summary>
    public static string[] JoinArguments(IPEndPoint server) =>
        ["--restarted", "--open-mp", "--net-lan", server.ToString()];

    private async Task StartVisitAsync()
    {
        if (_saved == null) return;
        _visit = new CancellationTokenSource();
        _refreshTimer.Start();
        if (_selectedId != null) _ = AskSelectedAsync();
        await RefreshAsync();
    }

    private void EndVisit()
    {
        _refreshTimer.Stop();
        _visit?.Cancel();
        _visit = null;
        _selection?.Cancel();
    }

    // --- The list

    private async Task RefreshAsync()
    {
        if (_visit == null || _isRefreshing) return;
        var visit = _visit;
        _isRefreshing = true;
        BtnRefresh.IsEnabled = false;
        ShowRows();
        try
        {
            await Task.WhenAll(ReadListAsync(visit.Token), AskAddedAsync(visit.Token));
        }
        catch (OperationCanceledException) { }
        finally
        {
            _isRefreshing = false;
            BtnRefresh.IsEnabled = true;
        }
        ShowRows();
        ShowSelected();
        // The player left the page and came back before this one had ended.
        if (_visit != null && _visit != visit) await RefreshAsync();
    }

    private async Task ReadListAsync(CancellationToken cancellation)
    {
        try
        {
            _listed = await _client.GetServersAsync(cancellation);
            _hasList = true;
            _listProblem = "";
            // The list is newer than what the servers said when they were asked, except for the ping.
            foreach (var server in _listed)
                if (_answers.TryGetValue(server.Id, out var answer))
                    _answers[server.Id] = answer with { Players = server.Players, MaxPlayers = server.MaxPlayers };
        }
        catch (Exception error) when (error is HttpRequestException or InvalidDataException or IOException ||
            error is OperationCanceledException && !cancellation.IsCancellationRequested)
        {
            _listProblem = "The public server list cannot be reached at the moment.";
        }
    }

    private async Task AskAddedAsync(CancellationToken cancellation)
    {
        // The selected one is already being asked, and a server answers only so often.
        var ids = _saved!.Added.Keys.Where(id => !(_isAsking && id == _selectedId)).ToList();
        await Task.WhenAll(ids.Select(async address =>
        {
            var answer = await AskAsync(address, cancellation);
            Remember(address, answer);
        }));
    }

    private void Remember(string id, ServerAnswer? answer)
    {
        if (answer == null) _answers.Remove(id);
        else _answers[id] = answer;
        if (answer?.Name.Length > 0 && _saved!.Added.ContainsKey(id)) TrySave(() => _saved.Add(id, answer.Name));
    }

    private IEnumerable<GameServerInfo> AllServers()
    {
        foreach (var server in _listed)
        {
            var answer = _answers.GetValueOrDefault(server.Id);
            yield return server with
            {
                IsFavourite = _saved!.IsFavourite(server.Id),
                MeasuredPing = answer?.Ping,
                Players = answer?.Players ?? server.Players,
                MaxPlayers = answer?.MaxPlayers ?? server.MaxPlayers,
                Protocol = answer?.Protocol ?? server.Protocol,
                GameVersion = answer?.GameVersion ?? server.GameVersion
            };
        }
        foreach (var (address, name) in _saved!.Added)
        {
            var answer = _answers.GetValueOrDefault(address);
            yield return new GameServerInfo
            {
                Id = address,
                Name = name.Length > 0 ? name : "Server added by you",
                IsAddedByPlayer = true,
                IsFavourite = _saved.IsFavourite(address),
                Players = answer?.Players ?? 0,
                MaxPlayers = answer?.MaxPlayers ?? 0,
                Protocol = answer?.Protocol ?? 0,
                GameVersion = answer?.GameVersion ?? 0,
                MeasuredPing = answer?.Ping
            };
        }
    }

    private GameServerInfo? Selected => _selectedId == null
        ? null : AllServers().FirstOrDefault(server => server.Id == _selectedId);

    private static ServerRow RowOf(GameServerInfo server) => new(
        server.Id,
        server.IsFavourite ? "★" : "",
        server.Name,
        server.Map.Length > 0 ? server.Map : "–",
        server.MaxPlayers > 0 ? $"{server.Players} / {server.MaxPlayers}" : "–",
        server.State switch
        {
            _ when server.IsOtherVersion => "Another version",
            "waiting" => "Waiting for players",
            "lobby" => "In the lobby",
            "playing" => "Playing",
            _ when server.MeasuredPing != null => "Running",
            _ => "No answer"
        },
        server switch
        {
            { MeasuredPing: int measured } => $"{measured} ms",
            { EstimatedPing: int estimated } => $"about {estimated} ms",
            _ => "–"
        });

    private void ShowRows()
    {
        if (_saved == null) return;
        var servers = AllServers().ToList();
        List<ServerRow> wanted = [.. _filter.Apply(servers).Select(RowOf)];
        // Changes only what differs, so that the list keeps its place and the keyboard its focus.
        _isFilling = true;
        for (var index = 0; index < wanted.Count; index++)
        {
            if (index == _rows.Count) _rows.Add(wanted[index]);
            else if (_rows[index] != wanted[index]) _rows[index] = wanted[index];
        }
        while (_rows.Count > wanted.Count) _rows.RemoveAt(_rows.Count - 1);
        ListServers.SelectedItem = _rows.FirstOrDefault(row => row.Id == _selectedId);
        _isFilling = false;

        TxtEmpty.Text = (_rows.Count, servers.Count) switch
        {
            ( > 0, _) => "",
            (_, > 0) => "No server fits your search.",
            _ when _isRefreshing && !_hasList => "Looking for servers…",
            _ when _listProblem.Length > 0 => _listProblem,
            _ => "No public server is running at the moment."
        };
    }

    private void Filter_Changed(object sender, RoutedEventArgs e)
    {
        _filter = _filter with
        {
            Search = TxtSearch.Text,
            HideFull = ChkHideFull.IsChecked == true,
            HideEmpty = ChkHideEmpty.IsChecked == true
        };
        ShowRows();
    }

    private void BtnSort_Click(object sender, RoutedEventArgs e)
    {
        var sort = Enum.Parse<ServerSort>((string)((Button)sender).Tag);
        _filter = _filter with { Sort = sort, IsReversed = _filter.Sort == sort && !_filter.IsReversed };
        ShowSortOrder();
        ShowRows();
    }

    private void ShowSortOrder()
    {
        foreach (var button in new[] { BtnSortName, BtnSortMap, BtnSortPlayers, BtnSortPing })
        {
            var name = (string)button.Tag;
            var arrow = name != _filter.Sort.ToString() ? "" : _filter.IsReversed ? "  ▲" : "  ▼";
            button.Content = name.ToUpperInvariant() + arrow;
        }
    }

    // The scroll bar makes the rows narrower, so the heads of the columns follow.
    private void ListServers_ScrollChanged(object sender, ScrollChangedEventArgs e)
    {
        if (e.OriginalSource is not ScrollViewer view) return;
        var barWidth = view.ComputedVerticalScrollBarVisibility == Visibility.Visible
            ? SystemParameters.VerticalScrollBarWidth : 0;
        ColumnHeads.Padding = new Thickness(13, 0, 12 + barWidth, 0);
    }

    private async void BtnRefresh_Click(object sender, RoutedEventArgs e)
    {
        if (_selectedId != null) _ = AskSelectedAsync();
        await RefreshAsync();
    }

    // --- The selected server

    private async void ListServers_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_isFilling) return;
        _selectedId = (ListServers.SelectedItem as ServerRow)?.Id;
        await AskSelectedAsync();
    }

    private async Task<ServerAnswer?> AskAsync(string id, CancellationToken cancellation)
    {
        var address = await FindAddressAsync(id, cancellation);
        // Not on this thread, whose other work would count as ping.
        return address == null ? null : await Task.Run(() => ServerProbe.AskAsync(address, cancellation), cancellation);
    }

    private async Task<IPEndPoint?> FindAddressAsync(string id, CancellationToken cancellation)
    {
        if (_addresses.TryGetValue(id, out var known) && DateTime.UtcNow - known.FoundAt < AddressIsGoodFor)
            return known.Address;
        IPEndPoint? address;
        try
        {
            address = ServerListClient.IsId(id)
                ? await _client.FindAddressAsync(id, cancellation)
                : await ServerAddress.ResolveAsync(id, cancellation);
        }
        // No such name, or no connection to ask for it.
        catch (Exception error) when (error is SocketException or ArgumentException) { return null; }
        if (address != null) _addresses[id] = (address, DateTime.UtcNow);
        return address;
    }

    private async Task AskSelectedAsync()
    {
        _selection?.Cancel();
        _selection = null;
        _selectedState = "";
        _isAsking = false;
        if (_visit == null || _selectedId is not { } id)
        {
            ShowSelected();
            return;
        }
        var selection = _selection = new CancellationTokenSource();
        _selectedState = "Asking the server…";
        _isAsking = true;
        ShowSelected();
        ServerAnswer? answer = null;
        var problem = "";
        try
        {
            await Task.Delay(SelectionSettles, selection.Token);
            answer = await AskAsync(id, selection.Token);
        }
        catch (Exception error) when (error is HttpRequestException or InvalidDataException or IOException or OperationCanceledException)
        {
            problem = (error as HttpRequestException)?.StatusCode == HttpStatusCode.TooManyRequests
                ? "You have asked for many servers. Try again in ten minutes."
                : "The public server list cannot be reached at the moment.";
        }
        if (selection.IsCancellationRequested) return;
        _isAsking = false;
        Remember(id, answer);
        // It may have moved since its address was found.
        if (answer == null) _addresses.Remove(id);
        _selectedState = (answer, problem) switch
        {
            (_, { Length: > 0 }) => problem,
            (null, _) => NotReachable,
            _ => ""
        };
        ShowRows();
        ShowSelected();
    }

    private void ShowSelected()
    {
        var server = Selected;
        BtnFavourite.IsEnabled = server != null;
        BtnFavourite.Content = server?.IsFavourite == true ? "Remove from favourites" : "Add to favourites";
        BtnRemove.Visibility = server?.IsAddedByPlayer == true ? Visibility.Visible : Visibility.Collapsed;
        BtnJoin.IsEnabled = !_isAsking && server is { MeasuredPing: not null, IsFull: false, IsOtherVersion: false };
        if (server == null)
        {
            TxtSelected.Text = _selectedId == null ? "Select a server" : "This server has left the list";
            TxtSelectedState.Text = _selectedId == null ? "Then its exact ping is measured." : "";
            return;
        }
        TxtSelected.Text = server.Name;
        TxtSelectedState.Text = _selectedState.Length > 0 ? _selectedState
            : server.IsOtherVersion ? "It runs another version of the game. Check for updates."
            : server.MeasuredPing == null ? NotReachable
            : server.IsFull ? "The server is full."
            : $"Ping {server.MeasuredPing} ms. Ready to join.";
    }

    private void BtnJoin_Click(object sender, RoutedEventArgs e)
    {
        if (_selectedId == null || _join == null || !_addresses.TryGetValue(_selectedId, out var known)) return;
        var refusal = _join(known.Address);
        if (refusal == null) return;
        _selectedState = refusal;
        ShowSelected();
        _selectedState = "";
    }

    private void BtnFavourite_Click(object sender, RoutedEventArgs e)
    {
        if (Selected is not { } server) return;
        TrySave(() => _saved!.SetFavourite(server.Id, !server.IsFavourite));
        ShowRows();
        ShowSelected();
    }

    // --- Servers that the player adds

    private async void BtnAdd_Click(object sender, RoutedEventArgs e) => await AddTypedAsync();

    private async void TxtAddress_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter && BtnAdd.IsEnabled) await AddTypedAsync();
    }

    private async Task AddTypedAsync()
    {
        if (_saved == null || _visit is not { } visit) return;
        var address = ServerAddress.Normalize(TxtAddress.Text);
        if (address == null)
        {
            TxtAddResult.Text = "Type an address such as 192.0.2.1:27930.";
            return;
        }
        BtnAdd.IsEnabled = false;
        TxtAddResult.Text = "Asking the server…";
        try
        {
            var answer = await AskAsync(address, visit.Token);
            visit.Token.ThrowIfCancellationRequested(); // The player has left the page.
            // Only then does it have a name to show it by.
            if (answer == null)
            {
                TxtAddResult.Text = "No server answers there.";
                return;
            }
            if (!TrySave(() => _saved.Add(address, answer.Name))) return;
            _answers[address] = answer;
            TxtAddress.Text = TxtAddResult.Text = "";
            _selectedId = address;
            ShowRows();
            ListServers.ScrollIntoView(ListServers.SelectedItem);
            await AskSelectedAsync();
        }
        catch (OperationCanceledException) { TxtAddResult.Text = ""; }
        finally { BtnAdd.IsEnabled = true; }
    }

    private async void BtnRemove_Click(object sender, RoutedEventArgs e)
    {
        if (Selected is not { IsAddedByPlayer: true } server) return;
        TrySave(() => _saved!.Remove(server.Id));
        _answers.Remove(server.Id);
        _selectedId = null;
        ShowRows();
        await AskSelectedAsync();
    }

    private bool TrySave(Action save)
    {
        try
        {
            save();
            return true;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            TxtAddResult.Text = "Your servers could not be saved.";
            return false;
        }
    }
}
