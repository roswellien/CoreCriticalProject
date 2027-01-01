using System.IO;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

internal static class MapLoadoutChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static async Task ExpectAsync(Func<Task> action, string field)
    {
        try { await action(); }
        catch (InvalidDataException error)
        {
            Require(error.Message.Contains(field),
                $"The error doesn't name the field {field}: {error.Message}");
            return;
        }
        throw new Exception($"A reply without {field} was accepted.");
    }

    private static JsonObject Options()
    {
        // Through text, as it comes from the bridge.
        return JsonNode.Parse("""
            {"weapons": [
                {"id": "MGUN", "name": "Machine Gun"},
                {"id": "ERPPC", "name": "ER PPC"},
                {"id": "LRM20", "name": "LRM-20"}],
             "weapon_aliases": {"machine gun": ["MGUN"], "clan er ppc": ["ERPPC"],
                "big gun": ["ERPPC", "LRM20"]},
             "mechs": {
                "madcat": {"player_mech": "mech_madcat", "max_tons": 100.0, "tech": "clan",
                    "weapons": ["MGUN", "ERPPC", "LRM20"],
                    "parts": {"right_arm": [{"firepoint": "firepoint01", "part": "rarm"},
                                             {"firepoint": "firepoint02", "part": "rarm"}],
                              "center_torso": [{"firepoint": "firepoint05", "part": "torso"}]},
                    "stock": {"armor_tons": 10.0, "heatsinks": 12, "jump_jets": 0,
                              "weapons": {"center_torso": ["MGUN"]}}},
                "orion": {"player_mech": "mech_orion", "max_tons": 75.0, "tech": "sphere",
                    "weapons": ["MGUN", "LRM20"],
                    "parts": {"left_arm": [{"firepoint": "firepoint06", "part": "larm"}]},
                    "stock": {"armor_tons": 9.0, "heatsinks": 13, "jump_jets": 2,
                              "weapons": {"left_arm": "MGUN"}}}}}
            """)!.AsObject();
    }

    internal static MapLoadoutChoices Choices() => MapLoadoutChoices.Read(Options());

    private static MapProject NewProject(string folder) =>
        MapProject.Create(folder, MapProject.NewDocument("raid", "Raid", "c1"));

    public static void RunDocument(string root)
    {
        var project = NewProject(Path.Combine(root, "doc"));
        var loadout = new MapLoadout(project);
        var choices = Choices();
        Require(!loadout.IsOwn, "A new map doesn't have a player_mech yet.");

        // Own mech on: the mech and its stock values in one undo step.
        loadout.UseOwn("mech_madcat", choices);
        Require(loadout.IsOwn && loadout.MechId == "mech_madcat" && loadout.ArmorTons == 10
            && loadout.HeatSinks == 12 && loadout.JumpJets == 0
            && loadout.Weapons()["center_torso"].SequenceEqual(["MGUN"]),
            "UseOwn didn't set the mech and its stock values.");
        Require(project.History.CanUndo, "UseOwn recorded no undo step.");
        project.History.Undo();
        Require(!loadout.IsOwn, "Undo didn't take the own mech off again.");
        project.History.Redo();
        Require(loadout.IsOwn && loadout.MechId == "mech_madcat", "Redo didn't bring it back.");

        // Changing the mech takes over the new mech's stock values, in one undo step.
        loadout.UseOwn("mech_orion", choices);
        Require(loadout.MechId == "mech_orion" && loadout.ArmorTons == 9 && loadout.HeatSinks == 13
            && loadout.JumpJets == 2 && loadout.Weapons()["left_arm"].SequenceEqual(["MGUN"]),
            "Changing the mech didn't take over its stock values.");
        project.History.Undo();
        Require(loadout.MechId == "mech_madcat" && loadout.HeatSinks == 12,
            "Changing the mech wasn't one undo step.");
        project.History.Redo();

        // Lancemates, drop_type, tonnage and unknown keys survive UsePilots.
        var drop = project.Document["drop_config"]!.AsObject();
        drop["lancemates"] = new JsonArray(new JsonObject
        {
            ["name"] = "Lt. Alan Mattila", ["mech"] = "mech_madcat", ["orders"] = "escort",
            ["extra"] = 7
        });
        drop["drop_type"] = "orbital_drop_pod";
        drop["tonnage"] = 75;
        drop["future_key"] = "kept";
        loadout.UsePilots();
        Require(!drop.ContainsKey("player_mech") && !drop.ContainsKey("weapons")
            && !drop.ContainsKey("armor_tons") && !drop.ContainsKey("heatsinks")
            && !drop.ContainsKey("jump_jets"), "UsePilots left an own key behind.");
        Require(drop["lancemates"] is JsonArray { Count: 1 }
            && drop["drop_type"]!.GetValue<string>() == "orbital_drop_pod"
            && drop["tonnage"]!.GetValue<int>() == 75
            && drop["future_key"]!.GetValue<string>() == "kept",
            "UsePilots removed more than the own keys.");
        project.History.Undo();
        Require(loadout.IsOwn && loadout.MechId == "mech_orion",
            "Undo didn't bring the own mech back.");

        // Weapons: a single name and a list are read as lists, and written as a list.
        loadout.UseOwn("mech_madcat", choices);
        loadout.AddWeapon("right_arm", "ERPPC");
        loadout.AddWeapon("right_arm", "Clan ER PPC"); // an old browser name stays as it is
        Require(loadout.Weapons()["right_arm"].SequenceEqual(["ERPPC", "Clan ER PPC"])
            && drop["weapons"]!["right_arm"] is JsonArray, "Weapons aren't written as a list.");
        loadout.SetWeapon("right_arm", 1, "LRM20");
        Require(loadout.Weapons()["right_arm"].SequenceEqual(["ERPPC", "LRM20"]),
            "A weapon wasn't changed.");
        loadout.RemoveWeapon("right_arm", 0);
        Require(loadout.Weapons()["right_arm"].SequenceEqual(["LRM20"]),
            "A weapon wasn't removed.");

        // A name the choices don't know stays; an old name matches by the reply's names.
        var madcat = choices.Mechs["mech_madcat"];
        Require(choices.WeaponFor("Clan ER PPC", madcat)?.Id == "ERPPC",
            "An old browser name isn't matched.");
        Require(choices.WeaponFor("BFG-9000", madcat) is null, "An unknown name was matched.");
        // The Orion can't carry the first weapon that this name means.
        Require(choices.WeaponFor("Big gun", madcat)?.Id == "ERPPC"
            && choices.WeaponFor("Big gun", choices.Mechs["mech_orion"])?.Id == "LRM20"
            && choices.WeaponFor("Big gun", null)?.Id == "ERPPC",
            "A name with two meanings isn't read for the mech.");
        loadout.SetWeapon("right_arm", 0, "BFG-9000");
        Require(loadout.Weapons()["right_arm"].SequenceEqual(["BFG-9000"]),
            "An unknown weapon wasn't kept.");

        // A part that can't hold weapons loses its key when its last weapon goes; when no key
        // would be left, an empty center_torso says so instead of "weapons": {} (the stock).
        var dropWeapons = project.Document["drop_config"]!.AsObject();
        dropWeapons["weapons"] = new JsonObject { ["left_leg"] = new JsonArray("MGUN") };
        loadout.RemoveWeapon("left_leg", 0);
        var savedWeapons = dropWeapons["weapons"]!.AsObject();
        Require(!savedWeapons.ContainsKey("left_leg")
            && savedWeapons["center_torso"] is JsonArray { Count: 0 },
            "Removing the last weapon of a part that can't hold weapons kept its key.");
        dropWeapons["weapons"] = new JsonObject
        {
            ["left_leg"] = new JsonArray("MGUN"),
            ["right_arm"] = new JsonArray("ERPPC")
        };
        loadout.RemoveWeapon("left_leg", 0);
        savedWeapons = dropWeapons["weapons"]!.AsObject();
        Require(!savedWeapons.ContainsKey("left_leg") && savedWeapons["right_arm"] is JsonArray,
            "Removing the last weapon of a no-weapon part left its key or dropped another.");
        dropWeapons["weapons"] = new JsonObject { ["left_leg"] = new JsonArray() };
        loadout.RemovePart("left_leg");
        savedWeapons = dropWeapons["weapons"]!.AsObject();
        Require(!savedWeapons.ContainsKey("left_leg")
            && savedWeapons["center_torso"] is JsonArray { Count: 0 },
            "\"Remove this part\" didn't take the key out.");

        // "none" and "" mean no weapon.
        Require(MapLoadout.NamesOf(JsonNode.Parse("""["MGUN", "none", ""]"""))!
                .SequenceEqual(["MGUN"])
            && MapLoadout.NamesOf(JsonValue.Create("NONE")) is null
            && MapLoadout.NamesOf(JsonValue.Create("")) is null,
            "\"none\" and \"\" don't mean no weapon.");

        // A whole number outside the int range reads as null.
        dropWeapons["heatsinks"] = JsonValue.Create(1e20);
        Require(loadout.HeatSinks is null, "A heat sink count outside the int range wasn't null.");

        // The mech names ignore case.
        var mixed = (JsonObject)Options().DeepClone();
        mixed["mechs"]!["madcat"]!["player_mech"] = "MECH_MADCAT";
        var mixedChoices = MapLoadoutChoices.Read(mixed);
        Require(mixedChoices.Mech("mech_madcat") is not null
            && mixedChoices.Mechs.ContainsKey("MECH_MADCAT"),
            "The mech names don't ignore case.");

        // Lancemates: add, change, remove; unknown fields stay.
        loadout.AddLancemate("Sgt. Epona Rhi", "mech_orion", "free_fire");
        var entries = loadout.Lancemates();
        Require(entries.Count == 2 && MapProject.ReadString(entries[1], "name") == "Sgt. Epona Rhi"
            && MapProject.ReadString(entries[1], "mech") == "mech_orion"
            && MapProject.ReadString(entries[1], "orders") == "free_fire",
            "A lancemate wasn't added.");
        loadout.SetLancemate(1, "Sgt. Rhi", "mech_madcat", "escort");
        entries = loadout.Lancemates();
        Require(MapProject.ReadString(entries[1], "name") == "Sgt. Rhi"
            && MapProject.ReadString(entries[1], "mech") == "mech_madcat"
            && MapProject.ReadString(entries[1], "orders") == "escort"
            && entries[0]!["extra"] is not null,
            "A lancemate wasn't changed, or lost a field.");
        loadout.RemoveLancemate(0);
        Require(loadout.Lancemates().Count == 1, "A lancemate wasn't removed.");
        Require(loadout.KeptFields().SequenceEqual(["Drop type", "Tonnage"]),
            "The kept fields aren't named.");
    }

    /// <summary>The builder uses a mech's stock values for what a map leaves out.</summary>
    public static void RunStock(string root)
    {
        var project = NewProject(Path.Combine(root, "stock"));
        var loadout = new MapLoadout(project) { Choices = Choices() };
        foreach (var weapons in new JsonObject?[] { null, [] })
        {
            // The builder doesn't mind the capitals, so Studio has to know the mech too.
            var drop = new JsonObject { ["player_mech"] = "mech_MadCat" };
            if (weapons is not null) drop["weapons"] = weapons;
            project.Document["drop_config"] = drop;
            var before = drop.DeepClone();
            Require(loadout.ArmorTons == 10 && loadout.HeatSinks == 12 && loadout.JumpJets == 0
                && loadout.Weapons()["center_torso"].SequenceEqual(["MGUN"]),
                "The stock values that the game uses aren't shown.");
            loadout.AddWeapon("right_arm", "ERPPC");
            Require(loadout.Weapons()["center_torso"].SequenceEqual(["MGUN"])
                && loadout.Weapons()["right_arm"].SequenceEqual(["ERPPC"])
                && drop["weapons"]!["center_torso"] is JsonArray,
                "Adding a weapon dropped the stock ones.");
            project.History.Undo();
            Require(JsonNode.DeepEquals(before, project.Document["drop_config"])
                && !project.History.CanUndo, "Adding the first weapon isn't one undo step.");
        }
        project.Document["drop_config"]!["armor_tons"] = "much";
        Require(loadout.ArmorTons is null, "An unreadable value is shown as the stock one.");
    }

    public static async Task RunBridgeAsync(string root)
    {
        var folders = new MapToolFolders(
            Path.Combine(root, "game"), Path.Combine(root, "mech3ax"), Path.Combine(root, "cache"));
        Directory.CreateDirectory(folders.Cache);
        var generation = Path.Combine(folders.Cache, "global_reader_1");
        Directory.CreateDirectory(generation);
        var sent = new List<List<string>>();
        JsonObject? reply = null;
        var bridge = new MapBridge("bridge.py", (arguments, _, _) =>
        {
            sent.Add([.. arguments]);
            return Task.FromResult((JsonObject)reply!.DeepClone());
        });

        // The choices: every field of the options is read, and the cache path is checked.
        reply = new JsonObject
        {
            ["ok"] = true,
            ["cache"] = generation,
            ["options"] = Options()
        };
        var choices = await bridge.LoadoutChoicesAsync(folders);
        Require(choices.Weapons.Count == 3 && choices.Mechs.Count == 2
            && choices.Mechs["mech_madcat"].Tons == 100
            && choices.Mechs["mech_madcat"].Mounts["right_arm"].Count == 2
            && choices.Mechs["mech_orion"].Stock.Weapons["left_arm"].SequenceEqual(["MGUN"])
            && choices.Mechs["mech_orion"].Stock.HeatSinks == 13
            && choices.WeaponFor("Clan ER PPC", null)?.Id == "ERPPC",
            "The loadout choices were read wrongly.");
        Require(sent[^1][3] == "map-loadout-options" && sent[^1].Contains("--game-root")
            && sent[^1].Contains("--cache-dir"), "The choices were sent the wrong arguments.");

        // A missing field in the reply is rejected.
        var broken = (JsonObject)Options().DeepClone();
        broken.Remove("weapons");
        reply["options"] = broken;
        await ExpectAsync(() => bridge.LoadoutChoicesAsync(folders), "weapons");
        var brokenMech = (JsonObject)Options().DeepClone();
        brokenMech["mechs"]!["madcat"]!.AsObject().Remove("stock");
        reply["options"] = brokenMech;
        await ExpectAsync(() => bridge.LoadoutChoicesAsync(folders), "stock");
        reply["options"] = Options();
        reply.Remove("cache");
        await ExpectAsync(() => bridge.LoadoutChoicesAsync(folders), "cache");
        reply["cache"] = generation;

        // The check: its arguments and its reply fields.
        var dropFile = Path.Combine(root, "drop_config.json");
        File.WriteAllText(dropFile, "{}");
        reply = new JsonObject
        {
            ["ok"] = true,
            ["problems"] = new JsonArray("drop_config: too heavy."),
            ["tons"] = 101.5,
            ["max_tons"] = 100.0
        };
        var check = await bridge.CheckLoadoutAsync(dropFile, folders.Cache);
        Require(check.Problems.SequenceEqual(["drop_config: too heavy."])
            && check.Tons == 101.5 && check.MaxTons == 100, "The check reply was read wrongly.");
        var sentCheck = sent[^1];
        Require(sentCheck[3] == "map-check-loadout"
            && sentCheck[sentCheck.IndexOf("--drop-config") + 1] == Path.GetFullPath(dropFile)
            && sentCheck[sentCheck.IndexOf("--cache-dir") + 1] == Path.GetFullPath(folders.Cache)
            && !sentCheck.Contains("--game-root"),
            "The check was sent the wrong arguments.");

        // Null tons are allowed; a missing or wrong-typed field is not.
        reply["tons"] = null;
        check = await bridge.CheckLoadoutAsync(dropFile, folders.Cache);
        Require(check.Tons is null && check.MaxTons == 100, "A null tons wasn't allowed.");
        reply.Remove("tons");
        await ExpectAsync(() => bridge.CheckLoadoutAsync(dropFile, folders.Cache), "tons");
        reply["tons"] = 101.5;
        reply.Remove("problems");
        await ExpectAsync(() => bridge.CheckLoadoutAsync(dropFile, folders.Cache), "problems");
        reply["problems"] = new JsonArray();
        reply["max_tons"] = "a lot";
        await ExpectAsync(() => bridge.CheckLoadoutAsync(dropFile, folders.Cache), "max_tons");
    }

    public static async Task RunPanelAsync(Application application, string root)
    {
        var project = NewProject(Path.Combine(root, "panel"));
        var loadout = new MapLoadout(project);
        var choices = Choices();
        var panel = new MapLoadoutPanel();
        panel.Show(loadout, null, choices);
        project.Changed += panel.Refresh;
        Require(panel.OwnSwitch.IsChecked == true
            && panel.OwnFields.Visibility == Visibility.Collapsed,
            "A new map doesn't start with the pilot's own mech on, editor hidden.");

        // Off shows the editor and sets one of the game's mechs.
        panel.OwnSwitch.IsChecked = false;
        SectionChecks.Click(panel.OwnSwitch);
        Require(loadout.IsOwn && loadout.MechId == choices.Mechs.Keys.First()
            && panel.OwnFields.Visibility == Visibility.Visible
            && panel.MechPicker.SelectedItem is ComboBoxItem { Tag: string first }
            && first == loadout.MechId, "Off didn't show the editor with a mech.");
        Require(panel.Parts.Children.Count == 2, "The parts with mounts aren't all shown.");

        // Changing the mech in the picker takes over its stock values.
        panel.MechPicker.SelectedItem = panel.MechPicker.Items.Cast<ComboBoxItem>()
            .First(item => (string)item.Tag == "mech_orion");
        Require(loadout.MechId == "mech_orion" && loadout.HeatSinks == 13,
            "Changing the mech in the picker didn't take over its stock values.");
        project.History.Undo();
        Require(loadout.IsOwn && loadout.MechId == "mech_madcat", "Undo didn't restore the mech.");
        project.History.Undo();
        Require(panel.OwnSwitch.IsChecked == true && !loadout.IsOwn
            && panel.OwnFields.Visibility == Visibility.Collapsed,
            "Undo didn't turn the pilot's own mech back on.");
        project.History.Redo();
        Require(loadout.IsOwn && loadout.MechId == "mech_madcat",
            "Redo didn't restore the own mech.");

        // A saved mech that Studio doesn't know is in the list. Choosing it changes nothing.
        project.SetDocumentField([MapLoadout.Section], "player_mech", "mech_ghost", "Ghost");
        var ghost = panel.MechPicker.SelectedItem;
        Require(ghost is ComboBoxItem { Tag: "mech_ghost" }, "An unknown mech isn't shown.");
        panel.MechPicker.SelectedItem = null;
        panel.MechPicker.SelectedItem = ghost;
        Require(loadout.MechId == "mech_ghost", "Choosing the unknown mech changed the loadout.");
        project.History.Undo();
        Require(loadout.MechId == "mech_madcat", "Undo didn't restore the known mech.");

        // The check: wait, cancel the check before, ignore an older answer, say a failure.
        var answers = new Queue<TaskCompletionSource<MapLoadoutCheck>>();
        var tokens = new List<CancellationToken>();
        panel.Check = (_, token) =>
        {
            tokens.Add(token);
            var answer = new TaskCompletionSource<MapLoadoutCheck>(
                TaskCreationOptions.RunContinuationsAsynchronously);
            answers.Enqueue(answer);
            return answer.Task;
        };
        loadout.SetHeatSinks(14);
        await WaitAsync(() => answers.Count == 1);
        Require(answers.Count == 1, "An edit didn't schedule a check.");
        loadout.SetJumpJets(2); // cancels the running check and schedules another
        await WaitAsync(() => answers.Count == 2);
        Require(answers.Count == 2 && tokens.Count == 2 && tokens[0].IsCancellationRequested,
            "A second edit didn't cancel the first check's token.");
        answers.Dequeue().SetResult(new MapLoadoutCheck(["old problem"], 90, 100));
        await Task.Delay(150);
        Require(!ShownProblems(panel).Contains("old problem"),
            "An old check's answer was shown as current.");
        answers.Dequeue().SetResult(new MapLoadoutCheck(["current problem"], 75.5, 100));
        await WaitAsync(() => ShownProblems(panel).Count > 0);
        Require(ShownProblems(panel).Contains("current problem")
            && panel.TonsText.Text.Contains("75.5") && panel.TonsText.Text.Contains("100"),
            "The current check's answer wasn't shown.");

        // Another edit of the map doesn't start a check, which would run Python again.
        project.Title = "Another title";
        await Task.Delay(450);
        Require(answers.Count == 0 && ShownProblems(panel).Contains("current problem"),
            "An edit outside the loadout checked the loadout again.");

        panel.Check = (_, _) =>
            Task.FromException<MapLoadoutCheck>(new InvalidOperationException("bridge down"));
        loadout.SetArmorTons(12);
        await WaitAsync(() => panel.CheckNote.Text.Contains("couldn't be checked"));
        Require(panel.CheckNote.Text.Contains("couldn't be checked")
            && panel.CheckNote.Text.Contains("bridge down"), "A failed check doesn't say so.");

        // Close cancels a check that is really running.
        panel.Check = (_, token) =>
        {
            tokens.Add(token);
            var answer = new TaskCompletionSource<MapLoadoutCheck>(
                TaskCreationOptions.RunContinuationsAsynchronously);
            answers.Enqueue(answer);
            return answer.Task;
        };
        loadout.SetHeatSinks(15);
        await WaitAsync(() => answers.Count == 1);
        panel.Close();
        Require(tokens.Count > 0 && tokens[^1].IsCancellationRequested,
            "Close didn't cancel a running check's token.");

        loadout.SetHeatSinks(14);
        CheckRows(panel, loadout);

        // Without the choices the saved values are shown read-only, with what is missing.
        var readOnly = new MapLoadoutPanel();
        readOnly.Show(loadout, null, null);
        readOnly.MechSection.IsExpanded = true;
        // The fields join the panel when it is laid out with the heading open.
        readOnly.Measure(new Size(300, 2000));
        readOnly.Arrange(new Rect(0, 0, 300, 2000));
        Require(!readOnly.OwnSwitch.IsEnabled && !readOnly.LanceFields.IsEnabled
            && readOnly.MechSection.IsEnabled
            && readOnly.MissingNote.Text.Length > 0 && readOnly.OwnSwitch.IsChecked == false
            && readOnly.OwnFields.Visibility == Visibility.Visible,
            "Without choices the panel isn't read-only, or doesn't say what is missing.");
    }

    /// <summary>A name that is being typed belongs to the map that is open then.</summary>
    public static Task RunOtherMapAsync(Application application, string root)
    {
        MapLoadout WithLancemate(string name)
        {
            var loadout = new MapLoadout(NewProject(Path.Combine(root, name)));
            loadout.AddLancemate(name, "mech_orion", "escort");
            return loadout;
        }
        var first = WithLancemate("first");
        var second = WithLancemate("second");
        var panel = new MapLoadoutPanel();
        // The cursor only leaves a box for real in a window.
        var window = new Window { Content = panel, ShowActivated = false, ShowInTaskbar = false };
        window.Show();
        try
        {
            panel.Show(first, null, Choices());
            panel.LanceSection.IsExpanded = true;
            window.UpdateLayout();
            var row = (StackPanel)panel.LanceList.Children[0];
            var name = ((WrapPanel)row.Children[0]).Children.OfType<TextBox>().Single();
            name.Focus();
            name.Text = "Half a na";
            panel.Show(second, null, Choices());
            Require(MapProject.ReadString(second.Lancemates()[0], "name") == "second",
                "A name typed for one map reached another.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    private static void CheckRows(MapLoadoutPanel panel, MapLoadout loadout)
    {
        // A weapon where this mech has no mount is refused by an export, so it must be shown.
        loadout.AddWeapon("head", "MGUN");
        Require(panel.Parts.Children.Count == 3, "A weapon on a part without mounts is hidden.");
        loadout.RemoveWeapon("head", 0);

        // Storing typed text must not replace the button that is being clicked.
        loadout.AddLancemate("Rhi", "mech_orion", "escort");
        var row = panel.LanceList.Children[0];
        var part = panel.Parts.Children[0];
        var names = ((WrapPanel)((StackPanel)row).Children[0]).Children.OfType<TextBox>().Single();
        names.Text = "Sgt. Rhi";
        panel.ArmorBox.Text = "11.5";
        panel.CommitPending();
        Require(MapProject.ReadString(loadout.Lancemates()[0], "name") == "Sgt. Rhi"
            && loadout.ArmorTons == 11.5, "Typed text wasn't stored before a save.");
        Require(ReferenceEquals(row, panel.LanceList.Children[0])
            && ReferenceEquals(part, panel.Parts.Children[0]),
            "Storing typed text built the rows again.");

        // Typed text is taken back before an undo, and never reaches another map.
        panel.JetsBox.Text = "9";
        names.Text = "Half a na";
        Require(panel.HasTyping && panel.DiscardTyping() && !panel.HasTyping
            && panel.JetsBox.Text == "2" && names.Text == "Sgt. Rhi" && loadout.JumpJets == 2,
            "Typed text wasn't taken back.");

        // A number that isn't usable keeps the old value and says so.
        panel.SinksBox.Text = "12.5";
        panel.CommitPending();
        Require(loadout.HeatSinks == 14 && panel.SinksBox.Text == "14"
            && panel.NumberError.Text.Length > 0, "Half a heat sink was stored.");
        panel.SinksBox.Text = "99999999999";
        panel.CommitPending();
        Require(loadout.HeatSinks == 14, "A number that is too large was stored.");
    }

    internal static async Task WaitAsync(Func<bool> isReached)
    {
        for (int turn = 0; turn < 100 && !isReached(); turn++) await Task.Delay(50);
    }

    private static List<string> ShownProblems(MapLoadoutPanel panel) =>
        (panel.ProblemList.ItemsSource as IEnumerable<string>)?.ToList() ?? [];
}
