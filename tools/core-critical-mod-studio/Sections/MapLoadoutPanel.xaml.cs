using System.Globalization;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Edits the drop_config of a map: the player's mech with its weapons by body part, armour, heat
/// sinks and jump jets, and the lancemates. After each edit the loadout is checked through the
/// bridge, through the Check function the section gives the panel.
/// </summary>
public partial class MapLoadoutPanel : UserControl
{
    // How long an edit waits before the loadout is checked again.
    private const int CheckDelayMilliseconds = 300;

    private sealed record NumberRow(TextBox Box, string Key, bool Whole)
    {
        public bool IsEdited { get; set; }
    }

    private sealed record LancemateRow(
        int Index, TextBox NameBox, ComboBox MechPicker, ComboBox OrdersPicker)
    {
        public bool IsNameEdited { get; set; }
    }

    private readonly List<NumberRow> numberRows = [];
    private readonly List<ComboBox> weaponPickers = [];
    private readonly List<LancemateRow> lanceRows = [];
    private readonly Style noteStyle;
    private MapLoadout? loadout;
    private MapSupport? support;
    private MapLoadoutChoices? choices;
    private string? choicesProblem;
    private MapLoadoutChoices? partChoices;
    private MapLoadoutChoices? lanceChoices;
    private string? partLayout;
    private string? checkedLoadout;
    private bool isRefreshing;
    private CancellationTokenSource? checkRun;
    private int checkSerial;
    private MapLoadoutCheck? lastCheck;
    private string? checkFailure;

    public MapLoadoutPanel()
    {
        InitializeComponent();
        noteStyle = CheckNote.Style;
        numberRows.Add(new NumberRow(ArmorBox, "armor_tons", Whole: false));
        numberRows.Add(new NumberRow(SinksBox, "heatsinks", Whole: true));
        numberRows.Add(new NumberRow(JetsBox, "jump_jets", Whole: true));
        foreach (var row in numberRows) ListenTo(row);
        Show(null, null, null);
    }

    /// <summary>Checks the saved drop_config through the bridge; the section gives this.</summary>
    public Func<JsonObject, CancellationToken, Task<MapLoadoutCheck>>? Check { get; set; }

    public void Show(MapLoadout? shown, MapSupport? shownSupport, MapLoadoutChoices? shownChoices)
    {
        // A new state cancels the check that is still running for the old one.
        CancelCheck();
        // Text typed for another map must not reach this one. Taking a box away ends the typing in
        // it, so its row has to be gone before the new map is set.
        foreach (var row in numberRows) row.IsEdited = false;
        lanceRows.Clear();
        LanceList.Children.Clear();
        loadout = shown;
        support = shownSupport;
        choices = shownChoices;
        choicesProblem = null;
        if (loadout is not null) loadout.Choices = choices;
        NumberError.Text = "";
        IsEnabled = loadout is not null;
        Refresh();
    }

    /// <summary>Gives the panel the choices once the map view prepared the game data.</summary>
    public void SetChoices(MapLoadoutChoices? shownChoices, string? problem = null)
    {
        choices = shownChoices;
        choicesProblem = problem;
        if (loadout is not null)
        {
            loadout.Choices = choices;
            CancelCheck();
            Refresh();
        }
    }

    /// <summary>Reads the project again, for undo, redo and other edits.</summary>
    public void Refresh()
    {
        isRefreshing = true;
        try
        {
            // A refresh from a switch, a mech change, undo or redo clears an old error.
            NumberError.Text = "";
            // On for a new map: without a player_mech the pilot's own mech decides.
            bool isOwn = loadout?.IsOwn == true;
            // A hidden box must not store its text, as in the lighting.
            if (!isOwn)
                foreach (var row in numberRows) row.IsEdited = false;
            OwnSwitch.IsChecked = !isOwn;
            OwnFields.Visibility = isOwn ? Visibility.Visible : Visibility.Collapsed;
            OwnNote.Text = UnusedNote("drop_config.player");
            LanceNote.Text = UnusedNote("drop_config.lance");
            MissingNote.Text = choices is null
                ? choicesProblem
                    ?? "The mechs and weapons are read from the game once the map view shows the "
                        + "ground. Until then the loadout can't be changed."
                : "";
            // Without the choices nothing can be offered or checked, so the fields are read-only. The
            // headings still open, to show what is saved.
            MechFields.IsEnabled = LanceFields.IsEnabled = choices is not null;
            ShowMech();
            ShowParts();
            ShowNumbers();
            ShowLancemates();
            ShowKept();
            LanceSection.Header =
                Heading("Lancemates", loadout?.Lancemates().Count ?? 0, false, LanceNote.Text);
        }
        finally { isRefreshing = false; }
        ScheduleCheck();
    }

    /// <summary>Stores the numbers and names that are still being typed.</summary>
    public void CommitPending()
    {
        foreach (var row in numberRows.Where(row => row.IsEdited).ToList()) Commit(row);
        foreach (var row in lanceRows.ToList()) CommitName(row);
    }

    public bool HasTyping =>
        numberRows.Any(row => row.IsEdited) || lanceRows.Any(row => row.IsNameEdited);

    /// <summary>Forgets typed values that aren't stored. Returns whether there were any.</summary>
    public bool DiscardTyping()
    {
        if (!HasTyping) return false;
        foreach (var row in numberRows) row.IsEdited = false;
        foreach (var row in lanceRows) row.IsNameEdited = false;
        Refresh();
        return true;
    }

    /// <summary>Cancels a running check; Close and Shutdown call this.</summary>
    public void Close() => CancelCheck();

    /// <summary>A heading that says what is below it while it's closed.</summary>
    /// <param name="unusedNote">What the game doesn't use of it, or an empty text.</param>
    internal static string Heading(string name, int count, bool hasProblem, string unusedNote)
    {
        var heading = hasProblem ? $"⚠ {name}" : name;
        if (count > 0) heading += $" ({count})";
        return unusedNote.Length > 0 ? $"{heading}, not used in game yet" : heading;
    }

    private string UnusedNote(string row) =>
        support is null || support.Fields.TryGetValue(row, out var state) && state.WorksInGame
            ? "" : support.States.GetValueOrDefault("saved") ?? "";

    private MapLoadoutMech? CurrentMech() =>
        loadout?.MechId is { } id ? choices?.Mech(id) : null;

    private void ShowMech()
    {
        MechPicker.Items.Clear();
        if (choices is not null)
            foreach (var mech in choices.Mechs.Values)
                MechPicker.Items.Add(new ComboBoxItem
                {
                    Content = MapLoadoutChoices.NameOfMech(mech.Id), Tag = mech.Id
                });
        ShowChoice(MechPicker, CurrentMech()?.Id ?? loadout?.MechId ?? "");
    }

    // The rows are only built again when their number changes. Otherwise a click on a button would
    // be lost, because leaving a typed field stores it and replaced the button under the mouse.
    private void ShowParts()
    {
        var mech = CurrentMech();
        var weapons = loadout?.Weapons() ?? new Dictionary<string, IReadOnlyList<string>>();
        var shown = new List<(string Part, int Mounts, IReadOnlyList<string> Saved, bool HasKey)>();
        // A part this version doesn't know is shown too, so that its weapons can be removed.
        foreach (var part in MapLoadout.Parts.Union(weapons.Keys))
        {
            int mounts = mech?.Mounts.TryGetValue(part, out var mountList) == true
                ? mountList.Count : 0;
            bool hasKey = weapons.ContainsKey(part);
            IReadOnlyList<string> saved = hasKey ? weapons[part] : [];
            // A part without a mount can't hold a weapon, but a saved one must stay removable,
            // also when its saved value is an empty list or null.
            if (mounts > 0 || saved.Count > 0 || hasKey) shown.Add((part, mounts, saved, hasKey));
        }

        var layout = (mech?.Id ?? "") + "|" + string.Join("|",
            shown.Select(part => $"{part.Part}:{part.Mounts}:{part.Saved.Count}:{part.HasKey}"));
        if (layout != partLayout || !ReferenceEquals(choices, partChoices))
        {
            partLayout = layout;
            partChoices = choices;
            weaponPickers.Clear();
            Parts.Children.Clear();
            foreach (var part in shown)
                Parts.Children.Add(CreatePart(part.Part, part.Mounts, part.Saved.Count, part.HasKey));
        }
        var saves = shown.SelectMany(part => part.Saved).ToList();
        for (int index = 0; index < saves.Count; index++)
            ShowWeapon(weaponPickers[index], saves[index]);
    }

    private StackPanel CreatePart(string part, int mounts, int weaponCount, bool hasKey)
    {
        var panel = new StackPanel { Margin = new Thickness(0, 0, 0, 8) };
        var name = MapLoadout.PartName(part);
        var mountText = mounts switch { 0 => "no mounts", 1 => "1 mount", _ => $"{mounts} mounts" };
        panel.Children.Add(new TextBlock
        {
            Text = CurrentMech() is null ? name : $"{name}, {mountText}"
        });
        for (int index = 0; index < weaponCount; index++)
            panel.Children.Add(CreateWeaponRow(part, index));
        if (mounts > 0)
            panel.Children.Add(CreateButton("Add a weapon", $"Add a weapon on the {name}",
                () => loadout!.AddWeapon(part, CurrentMech()!.Weapons[0])));
        else if (hasKey && weaponCount == 0)
            // The builder refuses this part's key itself, so removing it takes the key out.
            panel.Children.Add(CreateButton("Remove this part", $"Remove the {name}",
                () => loadout!.RemovePart(part)));
        return panel;
    }

    private StackPanel CreateWeaponRow(string part, int index)
    {
        var name = MapLoadout.PartName(part);
        var row = new StackPanel
        {
            Orientation = Orientation.Horizontal, Margin = new Thickness(0, 2, 0, 2)
        };
        var picker = new ComboBox
        {
            MinWidth = 150, Style = (Style)FindResource("StudioComboBox")
        };
        AutomationProperties.SetName(picker, $"Weapon {index + 1} on the {name}");
        var mechWeapons = CurrentMech()?.Weapons ?? [];
        foreach (var weapon in choices?.Weapons ?? [])
            if (mechWeapons.Contains(weapon.Id))
                picker.Items.Add(new ComboBoxItem { Content = weapon.Name, Tag = weapon.Id });
        picker.SelectionChanged += (_, _) =>
        {
            if (isRefreshing || loadout is null) return;
            if (picker.SelectedItem is ComboBoxItem { Tag: string id })
                loadout.SetWeapon(part, index, id);
        };
        weaponPickers.Add(picker);
        row.Children.Add(picker);
        row.Children.Add(CreateButton("Remove", $"Remove weapon {index + 1} on the {name}",
            () => loadout!.RemoveWeapon(part, index)));
        return row;
    }

    // An old name selects the weapon it means. Any other saved value is shown as what it is.
    private void ShowWeapon(ComboBox picker, string saved)
    {
        var weapon = choices?.WeaponFor(saved, CurrentMech());
        ShowChoice(picker, weapon?.Id ?? saved,
            weapon is null ? null : $"{weapon.Name} (not for this mech)");
    }

    private void ShowNumbers()
    {
        foreach (var row in numberRows)
        {
            // A box that is being typed in keeps its text, with the cursor in it.
            if (row.IsEdited) continue;
            double? value = row.Key switch
            {
                "armor_tons" => loadout?.ArmorTons,
                "heatsinks" => loadout?.HeatSinks,
                _ => loadout?.JumpJets
            };
            row.Box.Text = value is { } number
                ? number.ToString("0.####", CultureInfo.InvariantCulture) : "";
        }
    }

    // Like the weapons, the rows are only built again when their number changes.
    private void ShowLancemates()
    {
        var entries = loadout?.Lancemates() ?? [];
        if (lanceRows.Count != entries.Count || !ReferenceEquals(choices, lanceChoices))
        {
            lanceChoices = choices;
            lanceRows.Clear();
            LanceList.Children.Clear();
            for (int index = 0; index < entries.Count; index++) AddLancemateRow(index);
        }
        for (int index = 0; index < entries.Count; index++)
        {
            var row = lanceRows[index];
            var entry = entries[index];
            if (!row.IsNameEdited) row.NameBox.Text = MapProject.ReadString(entry, "name") ?? "";
            ShowChoice(row.MechPicker, MapProject.ReadString(entry, "mech") ?? "");
            ShowChoice(row.OrdersPicker, MapProject.ReadString(entry, "orders") ?? "");
        }
    }

    private void AddLancemateRow(int index)
    {
        var nameBox = new TextBox
        {
            Width = 150, Margin = new Thickness(0, 0, 4, 0),
            Style = (Style)FindResource("StudioTextBox")
        };
        AutomationProperties.SetName(nameBox, $"Lancemate {index + 1} name");
        var mechPicker = new ComboBox
        {
            MinWidth = 110, Margin = new Thickness(0, 0, 4, 0),
            Style = (Style)FindResource("StudioComboBox")
        };
        AutomationProperties.SetName(mechPicker, $"Lancemate {index + 1} mech");
        foreach (var mech in choices?.Mechs.Values ?? [])
            mechPicker.Items.Add(new ComboBoxItem
            {
                Content = MapLoadoutChoices.NameOfMech(mech.Id), Tag = mech.Id
            });
        var ordersPicker = new ComboBox
        {
            MinWidth = 100, Style = (Style)FindResource("StudioComboBox")
        };
        AutomationProperties.SetName(ordersPicker, $"Lancemate {index + 1} orders");
        foreach (var order in MapLoadout.OrderChoices)
            ordersPicker.Items.Add(new ComboBoxItem { Content = order.Name, Tag = order.Value });

        var row = new LancemateRow(index, nameBox, mechPicker, ordersPicker);
        lanceRows.Add(row);
        nameBox.TextChanged += (_, _) =>
        {
            if (!isRefreshing) row.IsNameEdited = true;
        };
        nameBox.LostKeyboardFocus += (_, _) => CommitName(row);
        nameBox.KeyDown += (_, pressed) =>
        {
            if (pressed.Key == Key.Enter) CommitName(row);
            else if (pressed.Key == Key.Escape && row.IsNameEdited)
            {
                row.IsNameEdited = false;
                Refresh();
            }
            else return;
            pressed.Handled = true;
        };
        mechPicker.SelectionChanged += (_, _) => StoreLancemate(row);
        ordersPicker.SelectionChanged += (_, _) => StoreLancemate(row);

        var fields = new WrapPanel();
        fields.Children.Add(nameBox);
        fields.Children.Add(mechPicker);
        fields.Children.Add(ordersPicker);
        var panel = new StackPanel { Margin = new Thickness(0, 0, 0, 8) };
        panel.Children.Add(fields);
        panel.Children.Add(CreateButton("Remove", $"Remove lancemate {index + 1}",
            () => loadout!.RemoveLancemate(index)));
        LanceList.Children.Add(panel);
    }

    private void CommitName(LancemateRow row)
    {
        if (row.IsNameEdited) StoreLancemate(row);
    }

    private void StoreLancemate(LancemateRow row)
    {
        // A row that is gone belongs to a map that was closed.
        if (isRefreshing || loadout is null || !lanceRows.Contains(row)) return;
        row.IsNameEdited = false;
        loadout.SetLancemate(row.Index, row.NameBox.Text, MechOf(row.MechPicker),
            OrdersOf(row.OrdersPicker));
    }

    private static string MechOf(ComboBox picker) =>
        picker.SelectedItem is ComboBoxItem { Tag: string id } ? id : "";

    private static string OrdersOf(ComboBox picker) =>
        picker.SelectedItem is ComboBoxItem { Tag: string orders } ? orders : "";

    private void ShowKept()
    {
        IReadOnlyList<string> kept = loadout is null ? [] : loadout.KeptFields();
        KeptNote.Text = kept.Count == 0 ? ""
            : $"{string.Join(" and ", kept)}: saved in the project, not used in game yet.";
    }

    private void ListenTo(NumberRow row)
    {
        row.Box.TextChanged += (_, _) =>
        {
            if (!isRefreshing) row.IsEdited = true;
        };
        row.Box.LostKeyboardFocus += (_, _) => Commit(row);
        row.Box.KeyDown += (_, pressed) =>
        {
            if (pressed.Key == Key.Enter) Commit(row);
            else if (pressed.Key == Key.Escape && row.IsEdited)
            {
                row.IsEdited = false;
                Refresh();
            }
            else return;
            pressed.Handled = true;
        };
    }

    private void Commit(NumberRow row)
    {
        if (!row.IsEdited || loadout is null || isRefreshing) return;
        row.IsEdited = false;
        string text = row.Box.Text.Trim();
        if (text.Length == 0)
        {
            Refresh();
            return;
        }
        if (!MapObjectFields.TryReadNumber(text, out var number)
            || (row.Whole && (number != Math.Truncate(number) || Math.Abs(number) > int.MaxValue)))
        {
            Refresh();
            // Set after the refresh, so that the refresh doesn't clear it again.
            NumberError.Text = row.Whole
                ? "Enter a whole number. The old value was kept."
                : "Enter a number. The old value was kept.";
            return;
        }
        NumberError.Text = "";
        switch (row.Key)
        {
            case "armor_tons":
                loadout.SetArmorTons(number);
                break;
            case "heatsinks":
                loadout.SetHeatSinks((int)number);
                break;
            default:
                loadout.SetJumpJets((int)number);
                break;
        }
    }

    private void OwnSwitched(object sender, RoutedEventArgs e)
    {
        if (isRefreshing || loadout is null) return;
        if (OwnSwitch.IsChecked == true)
        {
            loadout.UsePilots();
        }
        else if (choices is not null)
        {
            // Off starts the editor with one of the game's mechs, so that the switch doesn't
            // flip back on at the next refresh.
            loadout.UseOwn(SelectedMechId() ?? choices.Mechs.Keys.First(), choices);
        }
        Refresh();
    }

    // A saved mech that Studio doesn't know is in the list too, and has no stock values to use.
    private string? SelectedMechId() =>
        MechPicker.SelectedItem is ComboBoxItem { Tag: string id }
            && choices?.Mechs.ContainsKey(id) == true ? id : null;

    private void MechSelected(object sender, SelectionChangedEventArgs e)
    {
        // Changing the mech takes over its stock values, in one undo step.
        if (isRefreshing || loadout is null || choices is null) return;
        if (SelectedMechId() is { } id) loadout.UseOwn(id, choices);
    }

    private void AddLance(object sender, RoutedEventArgs e)
    {
        if (loadout is null || choices is null) return;
        loadout.AddLancemate("New lancemate", choices.Mechs.Keys.First(),
            MapLoadout.OrderChoices[0].Value);
    }

    private Button CreateButton(string text, string spokenName, Action action)
    {
        var button = new Button
        {
            Content = text, Padding = new Thickness(8, 2, 8, 2),
            Margin = new Thickness(0, 2, 4, 0), ToolTip = spokenName,
            Style = (Style)FindResource("StudioButton")
        };
        AutomationProperties.SetName(button, spokenName);
        button.Click += (_, _) => action();
        return button;
    }

    // A saved value that isn't offered stays as it is, and is shown as what it is.
    private static void ShowChoice(ComboBox picker, string value, string? otherName = null)
    {
        var known = picker.Items.OfType<ComboBoxItem>()
            .FirstOrDefault(item => item.Name != "Unknown" && (string)item.Tag == value);
        var unknown = picker.Items.OfType<ComboBoxItem>()
            .FirstOrDefault(item => item.Name == "Unknown");
        if (unknown is not null) picker.Items.Remove(unknown);
        if (known is null && value.Length > 0)
        {
            known = new ComboBoxItem
            {
                Name = "Unknown", Content = otherName ?? $"{value} (not known)", Tag = value
            };
            picker.Items.Add(known);
        }
        picker.SelectedItem = known;
    }

    // When the loadout changed it is checked again: the check before is cancelled, and an answer
    // for an older state or another project is ignored. Other edits of the map come here too, and
    // don't start Python again.
    private void ScheduleCheck()
    {
        var current = loadout?.IsOwn == true && Check is not null && choices is not null
            ? loadout.CheckDocument() : null;
        if (current is not null && current.ToJsonString() == checkedLoadout) return;
        CancelCheck();
        lastCheck = null;
        checkFailure = null;
        if (current is null)
        {
            ShowCheckState();
            return;
        }
        checkedLoadout = current.ToJsonString();
        checkRun = new CancellationTokenSource();
        ShowCheckState();
        var run = checkRun;
        int serial = ++checkSerial;
        var project = loadout!.Project;
        _ = RunCheckAsync(run, serial, project);
    }

    private async Task RunCheckAsync(CancellationTokenSource run, int serial, MapProject project)
    {
        MapLoadoutCheck? result = null;
        string? failure = null;
        try
        {
            await Task.Delay(CheckDelayMilliseconds, run.Token);
            if (IsStale(run, serial, project)) return;
            result = await Check!(loadout!.CheckDocument(), run.Token);
        }
        catch (OperationCanceledException)
        {
            return;
        }
        catch (Exception error)
        {
            if (IsStale(run, serial, project)) return;
            failure = error.Message;
        }
        finally
        {
            // The run has ended, so its token source is released; a later cancel finds none.
            if (ReferenceEquals(checkRun, run)) checkRun = null;
            run.Dispose();
        }
        if (IsStale(run, serial, project)) return;
        lastCheck = result;
        checkFailure = failure;
        ShowCheckState();
    }

    private bool IsStale(CancellationTokenSource run, int serial, MapProject project) =>
        run.IsCancellationRequested || serial != checkSerial
            || !ReferenceEquals(loadout?.Project, project);

    private void CancelCheck()
    {
        checkRun?.Cancel();
        checkRun = null;
        checkedLoadout = null;
    }

    // While a check runs, the old result is not shown as if it were current.
    private void ShowCheckState()
    {
        if (checkFailure is not null)
        {
            CheckNote.Text = $"The loadout couldn't be checked: {checkFailure}";
            CheckNote.Style = (Style)FindResource("StudioErrorText");
            ProblemList.ItemsSource = null;
            TonsText.Text = "";
        }
        else if (lastCheck is not null)
        {
            CheckNote.Text = "";
            CheckNote.Style = noteStyle;
            ProblemList.ItemsSource = lastCheck.Problems.ToList();
            TonsText.Text = lastCheck.Tons is { } tons && lastCheck.MaxTons is { } max
                ? string.Create(CultureInfo.InvariantCulture, $"{tons:0.##} of {max:0} tons") : "";
        }
        else
        {
            CheckNote.Text = checkRun is null ? "" : "Checking the loadout…";
            CheckNote.Style = noteStyle;
            ProblemList.ItemsSource = null;
            TonsText.Text = CurrentMech() is { } mech
                ? string.Create(CultureInfo.InvariantCulture, $"of {mech.Tons:0} tons") : "";
        }
        bool hasProblem = checkFailure is not null || lastCheck is { Problems.Count: > 0 };
        MechSection.Header = Heading("Player's mech", 0, hasProblem, OwnNote.Text);
    }
}
