using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

internal static class MapLightingChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static T RequireThrows<T>(Action action, string message) where T : Exception
    {
        try { action(); }
        catch (T error) { return error; }
        throw new Exception(message);
    }

    private static JsonObject Values(double hour, double sun) => new()
    {
        ["preset_name"] = "test", ["time_of_day"] = hour, ["azimuth"] = 90.0, ["elevation"] = 30.0,
        ["sun_color"] = new JsonArray(1.0, 0.5, 0.25), ["sun_strength"] = sun,
        ["ambient_color"] = new JsonArray(0.5, 0.5, 0.5), ["ambient_strength"] = 0.2,
        ["sky_tint"] = new JsonArray(0.1, 0.2, 0.3), ["sky_brightness"] = 1.0,
        ["horizon_low"] = 0.0, ["horizon_high"] = 0.45, ["is_interior"] = false
    };

    private static JsonObject Field(string name, int count, double most, string? group) => new()
    {
        ["name"] = name, ["count"] = count, ["least"] = 0, ["most"] = most, ["group"] = group
    };

    // The reply of the map tools, before it goes through text as the bridge gives it.
    private static JsonObject Reply()
    {
        var reply = new JsonObject
        {
            ["fields"] = new JsonArray(Field("azimuth", 1, 360, "sun"),
                Field("elevation", 1, 90, "sun"), Field("sun_color", 3, 4, "sun"),
                Field("sun_strength", 1, 4, "sun"), Field("ambient_color", 3, 4, "sun"),
                Field("ambient_strength", 1, 2, "sun"), Field("sky_tint", 3, 4, "sky"),
                Field("horizon_low", 1, 0.9, "sky"), Field("horizon_high", 1, 1, "sky"),
                Field("is_interior", 0, 1, null)),
            ["defaults"] = Values(18, 0.9), ["old_defaults"] = Values(18, 0.01),
            ["presets"] = new JsonArray(new JsonObject
            {
                ["id"] = "noon", ["title"] = "Noon", ["values"] = Values(12, 1.15)
            }),
            ["day"] = new JsonArray(
                Values(0, 0.1), Values(6, 0.4), Values(12, 1.15), Values(18, 0.9)),
            ["replaced"] = new JsonArray(new JsonObject
            {
                ["title"] = "Night", ["old"] = Values(23.5, 0.01), ["new"] = Values(23.5, 0.5)
            })
        };
        return reply;
    }

    // Through text, as it comes from the bridge.
    private static MapLightingChoices ReadText(JsonObject reply) =>
        MapLightingChoices.Read(JsonNode.Parse(reply.ToJsonString())!.AsObject());

    private static MapLightingChoices Choices() => ReadText(Reply());

    private static MapProject NewProject(string folder) =>
        MapProject.Create(folder, MapProject.NewDocument("dusk", "Dusk", "c1"));

    public static void RunDocument(string root)
    {
        var project = NewProject(Path.Combine(root, "map"));
        var lighting = new MapLighting(project, Choices());
        Require(!lighting.IsOwn && lighting.Problems().Count == 0 && MapLight.From(lighting) is null,
            "A new map doesn't keep its base's lighting.");

        // The defaults and no lighting are not the same thing.
        lighting.UseOwn();
        Require(project.Document["lighting"]!["sun_strength"]!.GetValue<double>() == 0.9,
            "Own lighting doesn't start with the map tools' defaults.");
        lighting.UseBase();
        Require(!project.Document.ContainsKey("lighting"), "The base's lighting isn't used again.");
        project.History.Undo();
        Require(lighting.IsOwn, "Undo didn't bring the own lighting back.");

        // A preset leaves what it doesn't know, and is one step.
        var own = project.Document["lighting"]!.AsObject();
        own["env_lights"] = new JsonArray(1);
        own["future_field"] = "kept";
        lighting.Apply(Choices().Presets[0].Values, "Preset");
        Require(lighting.TimeOfDay == 12 && own.ContainsKey("env_lights")
            && own.ContainsKey("future_field"), "A preset threw something away.");
        project.History.Undo();
        Require(lighting.TimeOfDay == 18, "A preset isn't one undo step.");

        // An old file's name for a field is read, and kept when the value changes.
        own.Remove("sun_strength");
        own["strength"] = 2.5;
        Require(lighting.Numbers("sun_strength") is [2.5], "An old field name isn't read.");
        lighting.Set("sun_strength", [3], "Change");
        Require(own["strength"]!.GetValue<double>() == 3 && !own.ContainsKey("sun_strength"),
            "An edit wrote a second name beside the old one.");

        lighting.Set("horizon_low", [0.5], "Change");
        Require(lighting.Problems().Single().Contains("horizon"), "A turned horizon isn't named.");
        lighting.Set("horizon_low", [0], "Change");
        lighting.Set("horizon_high", [0], "Change");
        lighting.Set("is_interior", true, "Change");
        Require(lighting.Problems().Count == 0, "Indoors can't go without a horizon.");
        own["sun_color"] = "red";
        own["elevation"] = 95;
        // Without a readable switch for indoors, the missing horizon is a problem too.
        own["is_interior"] = "no";
        Require(lighting.Problems().Count == 4 && MapLight.From(lighting) is null,
            "A broken value isn't named, or is shown in the view.");

        // An explicit null is a value of its own: it is named, and counts as different.
        var fresh = NewProject(Path.Combine(root, "nulls"));
        var ownLighting = new MapLighting(fresh, Choices());
        ownLighting.UseOwn();
        var freshOwn = fresh.Document["lighting"]!.AsObject();
        Require(ownLighting.Matches(ownLighting.Choices.Defaults, ownLighting.Choices.Defaults),
            "The defaults don't match themselves.");
        freshOwn["time_of_day"] = null;
        Require(ownLighting.Problems().Any(problem => problem == "Time of day isn't readable."),
            "An explicit null time of day isn't named.");
        freshOwn["time_of_day"] = 18;
        // A field of one number doesn't take an array.
        freshOwn["elevation"] = new JsonArray(30.0);
        Require(ownLighting.Problems().Any(problem => problem == "Sun height (degrees) isn't readable."),
            "A field of one number accepted an array.");
        freshOwn["elevation"] = 30;
        Require(ownLighting.Problems().Count == 0 && MapLight.From(ownLighting) is not null,
            "A readable lighting isn't shown as light.");
        freshOwn["elevation"] = 95;
        Require(MapLight.From(ownLighting) is null, "A field outside its limits is shown as light.");
        freshOwn["elevation"] = 30;
        freshOwn["sun_strength"] = null;
        Require(ownLighting.Problems().Any(problem => problem == "Sun strength isn't readable.")
            && !ownLighting.Matches(ownLighting.Choices.Defaults, ownLighting.Choices.Defaults),
            "An explicit null isn't named, or counts as the same in Matches.");

        // The choices refuse a field count outside 0 to 3, and nulls in presets and the day.
        var tooMany = Reply();
        tooMany["fields"]!.AsArray().Add(Field("extra", 4, 1, null));
        RequireThrows<InvalidDataException>(() => ReadText(tooMany),
            "A field count outside 0 to 3 was accepted.");
        var nullPreset = Reply();
        nullPreset["presets"]![0]!["values"]!.AsObject()["sun_strength"] = null;
        RequireThrows<InvalidDataException>(() => ReadText(nullPreset),
            "A null in a preset's values was accepted.");
        var nullDay = Reply();
        nullDay["day"]![0]!.AsObject()["azimuth"] = null;
        RequireThrows<InvalidDataException>(() => ReadText(nullDay),
            "A null in a day step was accepted.");
    }

    public static void RunDirection()
    {
        // The same as u.direction in the game's sun_lighting.hpp: 0 degrees is +X and 90 is +Z.
        foreach (var (azimuth, x, z) in new[]
            { (0.0, 1.0, 0.0), (90.0, 0.0, 1.0), (180.0, -1.0, 0.0), (270.0, 0.0, -1.0) })
        {
            var flat = MapLight.Direction(azimuth, 0);
            Require(Math.Abs(flat.X - x) < 1e-9 && Math.Abs(flat.Z - z) < 1e-9 && flat.Y == 0,
                $"The sun at {azimuth} degrees stands in the wrong place.");
        }
        Require(Math.Abs(MapLight.Direction(40, 90).Y - 1) < 1e-9, "The sun isn't overhead at 90.");
    }

    public static Task RunPanelAsync(Application application, string root)
    {
        var project = NewProject(Path.Combine(root, "panel"));
        var lighting = new MapLighting(project, Choices());
        var panel = new MapAtmospherePanel();
        MapLight? shown = null;
        panel.LightChanged += light => shown = light;
        panel.Show(lighting, null);
        project.Changed += panel.Refresh;
        Require(panel.BaseSwitch.IsChecked == true && shown is null
            && panel.OwnFields.Visibility == Visibility.Collapsed,
            "A map with its base's lighting shows values of its own.");

        panel.BaseSwitch.IsChecked = false;
        SectionChecks.Click(panel.BaseSwitch);
        Require(shown is not null && panel.OwnFields.Visibility == Visibility.Visible
            && panel.BoxesFor("sun_color").Count == 3, "The own lighting isn't shown.");

        panel.PresetPicker.SelectedIndex = 0;
        Require(lighting.TimeOfDay == 12 && panel.TimeText.Text.Contains("12:00")
            && panel.BoxesFor("sun_strength")[0].Text == "1.15" && panel.PresetPicker.SelectedIndex < 0,
            "A preset doesn't fill the fields, or can't be chosen twice.");
        panel.TimeSlider.Value = 6;
        panel.TimeSlider.Value = 18;
        project.History.Undo();
        Require(lighting.TimeOfDay == 12 && panel.TimeSlider.Value == 12,
            "Moving the time isn't one undo step.");
        panel.TimeSlider.Value = 6;
        panel.TimeSlider.RaiseEvent(new DragCompletedEventArgs(0, 0, false));
        panel.TimeSlider.Value = 18;
        project.History.Undo();
        Require(lighting.TimeOfDay == 6, "Two drags of the time became one undo step.");
        project.History.Undo();

        panel.BoxesFor("elevation")[0].Text = "95";
        panel.CommitPending();
        Require(lighting.Numbers("elevation") is [30] && panel.ErrorFor("elevation").Contains("0 to 90")
            && panel.BoxesFor("elevation")[0].Text == "30", "A value outside its limits was taken.");
        panel.BoxesFor("sun_color")[1].Text = "0,75";
        panel.CommitPending();
        Require(lighting.Numbers("sun_color") is [1, 0.75, 0.25], "A typed colour wasn't stored.");

        // A refused value keeps its error until a refresh clears it.
        panel.BoxesFor("elevation")[0].Text = "95";
        panel.CommitPending();
        Require(panel.ErrorFor("elevation").Contains("0 to 90"), "A refused value shows no error.");
        panel.Refresh();
        Require(panel.ErrorFor("elevation").Length == 0, "A refresh didn't clear the error.");
        // A readable colour has its swatch; an unreadable one loses it.
        var swatch = panel.SwatchFor("sun_color");
        Require(swatch is not null && swatch.Background is not null,
            "A readable colour has no swatch.");
        project.Document["lighting"]!.AsObject()["sun_color"] = "red";
        panel.Refresh();
        Require(swatch.Background is null && panel.ErrorFor("sun_color").Length == 0,
            "An unreadable colour kept its swatch, or a refresh showed an error.");

        // Leaving one box of a colour for another box of the same row doesn't commit yet, so the
        // three boxes are one undo step.
        // A window of a check never gets the keyboard, so the event is sent instead.
        static void Leave(TextBox box, TextBox next) => box.RaiseEvent(
            new KeyboardFocusChangedEventArgs(Keyboard.PrimaryDevice, 0, box, next)
            {
                RoutedEvent = Keyboard.LostKeyboardFocusEvent
            });
        var colour = panel.BoxesFor("sun_color");
        project.Document["lighting"]!.AsObject()["sun_color"] = new JsonArray(1.0, 0.75, 0.25);
        panel.Refresh();
        var colourBefore = lighting.Numbers("sun_color");
        Require(colourBefore is [1, 0.75, 0.25], "A readable colour wasn't read back.");
        colour[0].Text = "0.9";
        Leave(colour[0], colour[1]);
        Require(lighting.Numbers("sun_color")!.SequenceEqual(colourBefore!),
            "Moving inside one colour's boxes committed too early.");
        colour[1].Text = "0,6";
        Leave(colour[1], colour[2]);
        colour[2].Text = "0.1";
        Leave(colour[2], panel.BoxesFor("elevation")[0]);
        Require(lighting.Numbers("sun_color") is [0.9, 0.6, 0.1],
            "Leaving the colour's row didn't store its three boxes.");
        project.History.Undo();
        Require(lighting.Numbers("sun_color")!.SequenceEqual(colourBefore!),
            "A colour's three boxes weren't one undo step.");

        // Undoing the own lighting hides the box that is typed in, which must not store its text.
        panel.BaseSwitch.IsChecked = true;
        SectionChecks.Click(panel.BaseSwitch);
        panel.BaseSwitch.IsChecked = false;
        SectionChecks.Click(panel.BaseSwitch);
        panel.BoxesFor("elevation")[0].Text = "60";
        Require(panel.HasTyping, "Typed text doesn't count as a change.");
        project.History.Undo();
        panel.CommitPending();
        Require(!lighting.IsOwn && !panel.HasTyping,
            "Typed text turned the own lighting on again after an undo.");
        return Task.CompletedTask;
    }

    /// <summary>The times of day belong to a base, so another base needs its own.</summary>
    public static async Task RunBaseChangeAsync(Application application, string root)
    {
        var section = new MapSection();
        var asked = new List<string>();
        TaskCompletionSource? slow = null;
        section.LoadLightingChoices = async (baseOperation, _) =>
        {
            asked.Add(baseOperation);
            if (slow is not null) await slow.Task;
            return Choices();
        };
        await section.UseProjectAsync(NewProject(Path.Combine(root, "bases")));
        Require(section.AtmospherePanel.IsEnabled, "The lighting can't be edited.");
        section.Project!.SetBaseOperation("c3");
        section.Project.History.Undo();
        Require(asked.SequenceEqual(["c1", "c3"]) && section.AtmospherePanel.IsEnabled,
            "A base's times of day weren't read, or were read twice.");

        // The answer for a base that was left again must not be shown.
        slow = new TaskCompletionSource();
        section.Project.SetBaseOperation("c2");
        Require(!section.AtmospherePanel.IsEnabled, "The times of another base can still be chosen.");
        section.Project.History.Undo();
        slow.SetResult();
        await System.Windows.Threading.Dispatcher.Yield();
        Require(section.AtmospherePanel.IsEnabled && section.Project.BaseOperation == "c1",
            "Going back to a base didn't bring its times back.");
        section.Shutdown();
    }

    /// <summary>A map with the too dark values of an old preset gets the corrected ones.</summary>
    public static async Task RunCorrectionAsync(Application application, string root)
    {
        var section = new MapSection { LoadLightingChoices = (_, _) => Task.FromResult(Choices()) };
        MapProject Saved(string name, JsonObject? lighting)
        {
            var project = NewProject(Path.Combine(root, name));
            project.Document[MapLighting.Field] = lighting;
            return project;
        }

        // Whole numbers, another name and fields left out at their old defaults don't matter.
        var old = Values(23.5, 0.01);
        old["preset_name"] = "stealth";
        old["azimuth"] = 90;
        old.Remove("horizon_high");
        old.Remove("sun_strength");
        var night = Saved("night", old);
        var before = old.DeepClone();
        await section.UseProjectAsync(night);
        var panel = section.AtmospherePanel;
        Require(new MapLighting(night, Choices()).Numbers("sun_strength") is [0.5],
            "A map with an old preset's values didn't get the corrected ones.");
        Require(panel.CorrectedNote.Text.Contains("Night")
            && panel.CorrectedNote.Visibility == Visibility.Visible
            && section.Status.Text.Contains("Night"),
            "Nothing says that the lighting was corrected.");
        night.History.Undo();
        Require(JsonNode.DeepEquals(night.Document[MapLighting.Field], before)
            && panel.CorrectedNote.Text.Length == 0, "Undo didn't bring the old values back.");
        night.SetBaseOperation("c3");
        night.SetBaseOperation("c1");
        Require(JsonNode.DeepEquals(night.Document[MapLighting.Field], before),
            "The lighting was corrected again after it was undone.");

        // One changed value means that someone chose this lighting. No lighting is the base's own.
        var changed = Values(23.5, 0.01);
        changed["sky_brightness"] = 0.9;
        foreach (var (name, lighting) in new (string, JsonObject?)[]
            { ("changed", changed), ("new", Values(23.5, 0.5)), ("base", null) })
        {
            var project = Saved(name, lighting);
            var saved = lighting?.DeepClone();
            await section.UseProjectAsync(project);
            Require(JsonNode.DeepEquals(project.Document[MapLighting.Field], saved)
                && !project.History.CanUndo && panel.CorrectedNote.Text.Length == 0,
                $"The lighting of the map \"{name}\" was changed on opening.");
        }
        section.Shutdown();

        // The first map of a session is open before its presets are read. The note comes then.
        var presets = new TaskCompletionSource<MapLightingChoices>();
        var slow = new MapSection { LoadLightingChoices = (_, _) => presets.Task };
        var first = Saved("first", Values(23.5, 0.01));
        await slow.UseProjectAsync(first);
        Require(slow.Status.Text == "Map opened.", "The map didn't open before its presets.");
        presets.SetResult(Choices());
        for (int tries = 0; tries < 500 && !slow.Status.Text.Contains("Night"); tries++)
            await Task.Delay(10);
        Require(slow.Status.Text.Contains("Night")
            && slow.AtmospherePanel.CorrectedNote.Text.Contains("Night")
            && new MapLighting(first, Choices()).Numbers("sun_strength") is [0.5],
            "The first map of a session wasn't corrected, or nothing says so.");
        slow.Shutdown();
    }

    /// <summary>
    /// Two projects on one base share one running request, which stops with the section.
    /// </summary>
    public static async Task RunSharedChoicesAsync(Application application, string root)
    {
        int calls = 0;
        var gate = new TaskCompletionSource<MapLightingChoices>(
            TaskCreationOptions.RunContinuationsAsynchronously);
        var seen = new TaskCompletionSource<CancellationToken>(
            TaskCreationOptions.RunContinuationsAsynchronously);
        var section = new MapSection
        {
            LoadLightingChoices = (_, token) =>
            {
                calls++;
                seen.TrySetResult(token);
                return gate.Task;
            }
        };
        await section.UseProjectAsync(NewProject(Path.Combine(root, "shared-first")));
        await MapLoadoutChecks.WaitAsync(() => seen.Task.IsCompleted);
        Require(calls == 1, "Opening a map didn't read its base's lighting.");
        var token = seen.Task.Result;
        Require(!token.IsCancellationRequested,
            "The lighting choices' token was cancelled too early.");

        // A second project on the same base shares the one running request.
        await section.UseProjectAsync(NewProject(Path.Combine(root, "shared-second")));
        await Task.Delay(150);
        Require(calls == 1, "A second project on the same base started another request.");
        gate.SetResult(Choices());
        await MapLoadoutChecks.WaitAsync(() => section.AtmospherePanel.IsEnabled);
        Require(section.AtmospherePanel.IsEnabled && calls == 1,
            "The shared request didn't reach the second project.");
        section.Shutdown();
        Require(token.IsCancellationRequested,
            "Shutdown didn't cancel the lighting choices' token.");

        // A failed request is taken out again, so the next project on the base tries again, and
        // a section that was shut down shows no error for its stopped request.
        int retries = 0;
        var late = new TaskCompletionSource<MapLightingChoices>(
            TaskCreationOptions.RunContinuationsAsynchronously);
        var started = new TaskCompletionSource(
            TaskCreationOptions.RunContinuationsAsynchronously);
        var retrying = new MapSection
        {
            LoadLightingChoices = (_, _) =>
            {
                retries++;
                started.TrySetResult();
                if (retries == 1)
                    return Task.FromException<MapLightingChoices>(
                        new InvalidDataException("bridge down"));
                return late.Task;
            }
        };
        await retrying.UseProjectAsync(NewProject(Path.Combine(root, "retry")));
        await MapLoadoutChecks.WaitAsync(() => started.Task.IsCompleted);
        Require(retries == 1 && retrying.AtmospherePanel.LoadProblem.Text.Contains("bridge down"),
            "A failed request wasn't reported.");
        await retrying.UseProjectAsync(NewProject(Path.Combine(root, "retry-again")));
        await MapLoadoutChecks.WaitAsync(() => retries == 2);
        retrying.Shutdown();
        late.SetException(new InvalidDataException("bridge down"));
        await Task.Delay(150);
        Require(retries == 2 && retrying.AtmospherePanel.LoadProblem.Text.Length == 0,
            "A shut-down section showed an error for its stopped request, or read again.");
    }

    /// <summary>Every field that the map tools describe has a name on the screen.</summary>
    public static void RunNames([CallerFilePath] string thisFile = "")
    {
        var source = File.ReadAllText(Path.GetFullPath(Path.Combine(Path.GetDirectoryName(thisFile)!,
            "..", "..", "games", "mw3", "mod-tools", "editor", "core", "environment.py")));
        int start = source.IndexOf("ENV_FIELDS = [", StringComparison.Ordinal);
        var table = source[start..source.IndexOf("\n]", start, StringComparison.Ordinal)];
        var fields = Regex.Matches(table, @"\('(\w+)',").Select(match => match.Groups[1].Value).ToList();
        Require(fields.Count > 30, "The table of lighting fields wasn't found.");
        var unnamed = fields.Where(field => MapLightingNames.Of(field) == field).ToList();
        Require(unnamed.Count == 0, "These fields have no name: " + string.Join(", ", unnamed));
    }
}
