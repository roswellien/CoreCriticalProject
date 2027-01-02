using MW3RemasterLauncher.Core;
using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;

static class GraphicsPreferencesChecks
{
    /// <summary>#869: upscaling defaults to off, every FSR choice persists, settings saved before
    /// it load as off, and unknown values are refused.</summary>
    private static void CheckUpscaling(string root, SettingsManager settings,
        string savedSettingsPath,
        GraphicsPreferences choice)
    {
        static bool HasDefaults(GraphicsPreferences preferences) => preferences is
            { Upscaler: "off", UpscaleMode: "quality",
              UpscaleSharpness: "auto", FsrVersion: "auto" };
        if (!HasDefaults(choice) || !HasDefaults(GraphicsPreferences.From(new LauncherSettings())))
            throw new Exception(
                "Upscaling must default to off, quality, automatic sharpness and version.");

        var fsr = choice with
            { Upscaler = "fsr", UpscaleMode = "balanced",
              UpscaleSharpness = "80", FsrVersion = "3" };
        fsr.ApplyTo(settings.Current);
        settings.Save();
        if (GraphicsPreferences.From(new SettingsManager(root, root).Current) != fsr)
            throw new Exception("The FSR choices did not persist.");
        // Turning FSR off keeps its other choices for next time.
        var fsrTurnedOff = fsr with { Upscaler = "off" };
        fsrTurnedOff.ApplyTo(settings.Current);
        settings.Save();
        if (GraphicsPreferences.From(new SettingsManager(root, root).Current) != fsrTurnedOff)
            throw new Exception("Turning FSR off lost its other choices.");

        var olderSettings = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
        foreach (var name in new[] { "Upscaler", "UpscaleMode", "UpscaleSharpness", "FsrVersion" })
            if (!olderSettings.Remove(name))
                throw new Exception($"The saved settings file has no {name} entry.");
        File.WriteAllText(savedSettingsPath, olderSettings.ToJsonString());
        if (!HasDefaults(GraphicsPreferences.From(new SettingsManager(root, root).Current)))
            throw new Exception("Settings saved before upscaling must load as off.");

        var unknownChoices = new[]
        {
            choice with { Upscaler = "dlss" },
            choice with { UpscaleMode = "ultra" },
            choice with { UpscaleSharpness = "101" },
            choice with { FsrVersion = "4" }
        };
        foreach (var unknown in unknownChoices)
        {
            var refused = false;
            try { unknown.Validate(); }
            catch (InvalidOperationException) { refused = true; }
            if (!refused)
                throw new Exception("An unknown upscaling choice passed validation: " + unknown);
        }

        // A hand-edited file, or one from a later launcher, reads as the defaults. Saving such a
        // value stays refused, as checked above.
        var unknownSaved = new LauncherSettings
            { Upscaler = "dlss", UpscaleMode = "ultra", UpscaleSharpness = "60",
              FsrVersion = null };
        if (!HasDefaults(GraphicsPreferences.From(unknownSaved)))
            throw new Exception("Unknown saved upscaling values did not read as the defaults.");

        choice.ApplyTo(settings.Current);
        settings.Save();
    }

    public static void Run()
    {
        var root=Path.Combine(Path.GetTempPath(),"MW3GraphicsSetup-"+Guid.NewGuid().ToString("N"));
        try
        {
            var settings=new SettingsManager(root,root);
            if(settings.Current.InitialSetupCompleted || settings.Current.DynamicLighting || settings.Current.Shadows || settings.Current.Headlights ||
               !settings.Current.WaterDetail || !settings.Current.CloudDetail || settings.Current.DrawDistance != 800 ||
               settings.Current.Vsync || !settings.Current.UpscaledCutscenes)
                throw new Exception("Fresh setup must start with stock lighting and remain incomplete");
            settings.Current.ActivePacks.Add("test.keep-pack");
            settings.Save();
            if(new SettingsManager(root,root).Current.InitialSetupCompleted)
                throw new Exception("Saving/cancelling defaults completed first-run setup");
            var choice=new GraphicsPreferences(2560,1440,"windowed","4",8,1600,true,true,true,false,true, Vsync: true);
            choice.ApplyTo(settings.Current);
            settings.Current.InitialSetupCompleted=true;
            settings.Save();
            var loaded=new SettingsManager(root,root).Current;
            if(GraphicsPreferences.From(loaded)!=choice || !loaded.InitialSetupCompleted || loaded.Fullscreen ||
               !loaded.ActivePacks.SequenceEqual(new[]{"test.keep-pack"}))
                throw new Exception("Setup graphics did not persist independently of pack selection");
            (choice with { Vsync = false }).ApplyTo(settings.Current);
            settings.Save();
            if (new SettingsManager(root, root).Current.Vsync)
                throw new Exception("Turning VSync off did not persist.");
            (choice with { UpscaledCutscenes = false }).ApplyTo(settings.Current);
            settings.Save();
            if (new SettingsManager(root, root).Current.UpscaledCutscenes)
                throw new Exception("Turning Upscaled cutscenes off did not persist.");
            // #771: mech normal maps default to Light, persist, and reject unknown levels.
            if (choice.MechNormalMaps != "light" || new LauncherSettings().MechNormalMaps != "light")
                throw new Exception("Mech normal maps must default to light.");
            (choice with { MechNormalMaps = "strong" }).ApplyTo(settings.Current);
            settings.Save();
            if (new SettingsManager(root, root).Current.MechNormalMaps != "strong")
                throw new Exception("The mech normal map level did not persist.");
            var savedSettingsPath = Directory.GetFiles(root, "*.json", SearchOption.AllDirectories)
                .Single(path => File.ReadAllText(path).Contains("\"MechNormalMaps\""));
            var withoutLevel = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
            withoutLevel.Remove("MechNormalMaps");
            File.WriteAllText(savedSettingsPath, withoutLevel.ToJsonString());
            if (new SettingsManager(root, root).Current.MechNormalMaps != "light")
                throw new Exception("Settings saved before the mech normal maps option must load as light.");
            var rejectedLevel = false;
            try { (choice with { MechNormalMaps = "12x" }).Validate(); }
            catch (InvalidOperationException) { rejectedLevel = true; }
            if (!rejectedLevel)
                throw new Exception("An unknown mech normal map level passed validation.");
            // #895: missile exhaust defaults to on, persists off, and old settings load as on.
            if (!choice.MissileExhaust || !new LauncherSettings().MissileExhaust)
                throw new Exception("Missile exhaust must default to on.");
            (choice with { MissileExhaust = false }).ApplyTo(settings.Current);
            settings.Save();
            if (new SettingsManager(root, root).Current.MissileExhaust)
                throw new Exception("Turning Missile exhaust off did not persist.");
            var withoutExhaust = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
            if (!withoutExhaust.Remove("MissileExhaust"))
                throw new Exception("The saved settings file has no MissileExhaust entry.");
            File.WriteAllText(savedSettingsPath, withoutExhaust.ToJsonString());
            if (!new SettingsManager(root, root).Current.MissileExhaust)
                throw new Exception("Settings saved before the missile exhaust option must load as on.");
            // #1283: Night Visibility defaults to off, persists, and old settings load as off.
            if (choice.NightVisibility != "off" || new LauncherSettings().NightVisibility != "off")
                throw new Exception("Night Visibility must default to off.");
            (choice with { NightVisibility = "high" }).ApplyTo(settings.Current);
            settings.Save();
            if (GraphicsPreferences.From(new SettingsManager(root, root).Current).NightVisibility != "high")
                throw new Exception("The Night Visibility level did not persist.");
            var withoutNightVisibility = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
            if (!withoutNightVisibility.Remove("NightVisibility"))
                throw new Exception("The saved settings file has no NightVisibility entry.");
            File.WriteAllText(savedSettingsPath, withoutNightVisibility.ToJsonString());
            if (new SettingsManager(root, root).Current.NightVisibility != "off")
                throw new Exception("Settings saved before Night Visibility must load as off.");
            CheckUpscaling(root, settings, savedSettingsPath, choice);
            // #1287: Daytime Lighting defaults to off and persists.
            if (choice.DaytimeLighting || new LauncherSettings().DaytimeLighting)
                throw new Exception("Daytime Lighting must default to off.");
            (choice with { DaytimeLighting = true }).ApplyTo(settings.Current);
            settings.Save();
            if (!GraphicsPreferences.From(new SettingsManager(root, root).Current).DaytimeLighting)
                throw new Exception("Daytime Lighting did not persist.");
            var rejectedNightVisibility = false;
            try { (choice with { NightVisibility = "bright" }).Validate(); }
            catch (InvalidOperationException) { rejectedNightVisibility = true; }
            if (!rejectedNightVisibility)
                throw new Exception("An unknown Night Visibility level passed validation.");
            // #1446: the ammo multiplier defaults to 1x, persists, and old settings load as 1x.
            if (choice.AmmoMultiplier != "1" || new LauncherSettings().AmmoMultiplier != "1")
                throw new Exception("The ammo multiplier must default to 1x.");
            (choice with { AmmoMultiplier = "2" }).ApplyTo(settings.Current);
            settings.Save();
            var reloadedAmmo = GraphicsPreferences.From(new SettingsManager(root, root).Current);
            if (reloadedAmmo.AmmoMultiplier != "2")
                throw new Exception("The ammo multiplier did not persist.");
            var savedJson = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
            if (!savedJson.Remove("AmmoMultiplier"))
                throw new Exception("The saved settings file has no AmmoMultiplier entry.");
            File.WriteAllText(savedSettingsPath, savedJson.ToJsonString());
            if (new SettingsManager(root, root).Current.AmmoMultiplier != "1")
                throw new Exception("Settings saved before the Ammo setting must load as 1x.");
            // A hand-edited value must not block play: the helper reads it as 1x, so the panel
            // and the launch agree.
            var handEdited = new LauncherSettings { AmmoMultiplier = "4" };
            if (GraphicsPreferences.SavedAmmoMultiplier(handEdited) != "1")
                throw new Exception("An unknown saved ammo multiplier did not read as 1x.");
            var rejectedAmmoMultiplier = false;
            try { (choice with { AmmoMultiplier = "4" }).Validate(); }
            catch (InvalidOperationException) { rejectedAmmoMultiplier = true; }
            if (!rejectedAmmoMultiplier)
                throw new Exception("An unknown ammo multiplier passed validation.");
            // #1049: enhanced explosions, world weather and canopy raindrops default off, persist
            // across restart, preserve canopy drops while weather is off, and load off from legacy files.
            if (choice.EnhancedExplosions || choice.WorldRain || choice.CanopyDrops ||
                new LauncherSettings().EnhancedExplosions || new LauncherSettings().WorldRain ||
                new LauncherSettings().CanopyDrops)
                throw new Exception("Optional effects must default off.");
            (choice with { EnhancedExplosions = true, WorldRain = true, CanopyDrops = true }).ApplyTo(settings.Current);
            settings.Save();
            var reloadedEffects = new SettingsManager(root, root).Current;
            if (!reloadedEffects.EnhancedExplosions || !reloadedEffects.WorldRain || !reloadedEffects.CanopyDrops ||
                GraphicsPreferences.From(reloadedEffects) != (choice with
                {
                    EnhancedExplosions = true, WorldRain = true, CanopyDrops = true
                }))
                throw new Exception("Optional effects did not round-trip across restart.");
            // Turning World weather off preserves the saved Canopy raindrops choice.
            (choice with { EnhancedExplosions = true, WorldRain = false, CanopyDrops = true }).ApplyTo(settings.Current);
            settings.Save();
            var weatherOff = new SettingsManager(root, root).Current;
            if (!weatherOff.EnhancedExplosions || weatherOff.WorldRain || !weatherOff.CanopyDrops)
                throw new Exception("Turning world weather off erased the saved canopy raindrops preference.");
            var withoutEffects = JsonNode.Parse(File.ReadAllText(savedSettingsPath))!.AsObject();
            withoutEffects.Remove("EnhancedExplosions");
            withoutEffects.Remove("WorldRain");
            withoutEffects.Remove("CanopyDrops");
            File.WriteAllText(savedSettingsPath, withoutEffects.ToJsonString());
            var legacyEffects = new SettingsManager(root, root).Current;
            if (legacyEffects.EnhancedExplosions || legacyEffects.WorldRain || legacyEffects.CanopyDrops)
                throw new Exception("Legacy settings without optional effect keys must load them as off.");
            // Restore saved settings state for subsequent checks.
            choice.ApplyTo(settings.Current);
            settings.Save();
            var headlightStore=new HeadlightBindings(root);
            if(headlightStore.Load()!=new HeadlightBinding())throw new Exception("Fresh headlight settings must default to L");
            var nativeSession=Path.Combine(root,"headlight-native");
            Directory.CreateDirectory(nativeSession);
            if(headlightStore.WriteNativeBinding(nativeSession,true)==null ||
               File.ReadAllText(Path.Combine(nativeSession,"mw3-headlights.txt"))!="CC_MW3_HEADLIGHTS_V1\n38 -1\n")
                throw new Exception("Default headlight binding native file format changed");
            var headlightPath=Path.Combine(root,"controls","mw3-headlights-v1.json");
            Directory.CreateDirectory(Path.GetDirectoryName(headlightPath)!);
            // JsonSerializer.Serialize's default options have written Key since 5ca34624,
            // including 0 for a clear; a missing Key means the binding was never set.
            File.WriteAllText(headlightPath,"{\"Version\":1,\"Button\":-1}");
            if (headlightStore.Load() != new HeadlightBinding())
                throw new Exception("A legacy headlight file must default to L with no mouse binding.");
            var clearedBinding=new HeadlightBinding {Key=0,Button=-1};
            headlightStore.Save(clearedBinding);
            if(!File.ReadAllText(headlightPath).Contains("\"Key\": 0") || headlightStore.Load()!=clearedBinding ||
               headlightStore.WriteNativeBinding(nativeSession,true)!=null)
                throw new Exception("An explicitly cleared headlight binding did not persist");
            var headlightBinding=new HeadlightBinding {Key=0x223,Button=3};
            headlightStore.Save(headlightBinding);
            if(headlightStore.Load()!=headlightBinding || headlightStore.WriteNativeBinding(nativeSession,true)==null ||
               File.ReadAllText(Path.Combine(nativeSession,"mw3-headlights.txt"))!="CC_MW3_HEADLIGHTS_V1\n547 3\n")
                throw new Exception("Saved headlight binding was changed or not written to the native file");
            (choice with {DynamicLighting=false}).ApplyTo(loaded);
            if(!loaded.Headlights)throw new Exception("Lighting off lost headlight preference");
            if(loaded.WaterDetail || !loaded.CloudDetail)throw new Exception("Surface detail choices did not persist");
            foreach(var invalid in new[]{new HeadlightBinding{Key=0x43},new HeadlightBinding{Button=26},new HeadlightBinding{Version=2}})
            {
                try{headlightStore.Save(invalid);throw new Exception("Invalid headlight binding accepted");}
                catch(InvalidDataException){}
                if(headlightStore.Load()!=headlightBinding)throw new Exception("Invalid write replaced binding");
            }
            CheckMouseHeadlights(headlightStore, headlightPath, nativeSession);
            var before=JsonSerializer.Serialize(loaded);
            try{(choice with{AnisotropicFiltering=3}).ApplyTo(loaded);throw new Exception("Unsupported AF accepted");}
            catch(InvalidOperationException){}
            if(JsonSerializer.Serialize(loaded)!=before)throw new Exception("Failed graphics validation partially changed settings");
            try
            {
                (choice with { DrawDistance = 1000 }).ApplyTo(loaded);
                throw new Exception("Unsupported scenery distance accepted");
            }
            catch(InvalidOperationException){}
            if(JsonSerializer.Serialize(loaded)!=before)throw new Exception("Failed scenery validation partially changed settings");
            var expectedDistances = new[] { 800, 1200, 1600, 2400, 3200 };
            var acceptedDistances = new List<int>();
            for (var distance = 0; distance <= NativeGameRunner.MaxDrawDistance + 1; ++distance)
            {
                var graphicsAccepted = true;
                try { (choice with { DrawDistance = distance }).Validate(); }
                catch (InvalidOperationException) { graphicsAccepted = false; }
                var nativeAccepted = true;
                try
                {
                    var nativeDistance = NativeGameRunner.PreviewDrawDistance(distance,
                        out var reduced);
                    if (nativeDistance != distance || reduced)
                        throw new Exception("Native scenery selection was reduced");
                }
                catch (InvalidOperationException) { nativeAccepted = false; }
                if (graphicsAccepted != nativeAccepted)
                    throw new Exception("Graphics and native scenery validation disagree");
                if (graphicsAccepted) acceptedDistances.Add(distance);
            }
            if (!acceptedDistances.SequenceEqual(expectedDistances) ||
                NativeGameRunner.MaxDrawDistance != 3200)
                throw new Exception("Launcher scenery distances differ from the supported set");
            // Legacy installations keep their choices and do not reopen first-run setup.
            File.WriteAllText(settings.SettingsPath,"{\"Width\":3440,\"Height\":1440,\"WindowMode\":\"windowed\",\"AntiAliasing\":\"2\",\"DrawDistance\":3200,\"ActivePacks\":[\"test.existing\"]}");
            loaded=new SettingsManager(root,root).Current;
            if(!loaded.InitialSetupCompleted || loaded.Width!=3440 || loaded.AntiAliasing!="2" ||
               loaded.DrawDistance!=3200 || !loaded.ActivePacks.Contains("test.existing") ||
               loaded.DynamicLighting || loaded.Shadows || loaded.Headlights ||
               !loaded.WaterDetail || !loaded.CloudDetail)
                throw new Exception("Existing launcher settings were reset by setup migration");
            foreach (var legacyStyle in new[] { "modern", "original" })
            foreach (var legacyFlare in new[] { true, false })
            foreach (var dynamicLighting in new[] { true, false })
            {
                File.WriteAllText(settings.SettingsPath, JsonSerializer.Serialize(new {
                    FlareStyle = legacyStyle, LensFlare = legacyFlare,
                    DynamicLighting = dynamicLighting, Width = 2560
                }));
                var migrated = new SettingsManager(root, root);
                if (migrated.Current.DynamicLighting != dynamicLighting || migrated.Current.Width != 2560)
                    throw new Exception("Retired flare settings interfered with saved preferences.");
                migrated.Save();
                var saved = JsonNode.Parse(File.ReadAllText(settings.SettingsPath))!.AsObject();
                if (saved.ContainsKey("FlareStyle") || saved.ContainsKey("LensFlare"))
                    throw new Exception("Retired flare settings must not be saved again.");
            }
            Console.WriteLine("First-run graphics validation, persistence, cancellation marker and legacy preference preservation passed.");
        }
        finally{if(Directory.Exists(root))Directory.Delete(root,true);}
    }
    private static void CheckMouseHeadlights(HeadlightBindings store, string jsonPath, string session)
    {
        var wirePath = Path.Combine(session, "mw3-headlights.txt");
        for (var mouse = 0; mouse <= 7; mouse++)
        {
            var binding = new HeadlightBinding { Key = 0, Button = -1, Mouse = mouse };
            store.Save(binding);
            using var json = JsonDocument.Parse(File.ReadAllText(jsonPath));
            if (json.RootElement.GetProperty("Version").GetInt32() != 1 || store.Load() != binding)
                throw new Exception("Headlight mouse binding was not saved as a JSON v1 profile.");
            if (mouse > 0 && (store.WriteNativeBinding(session, true) != wirePath ||
                File.ReadAllText(wirePath) != FormattableString.Invariant($"CC_MW3_HEADLIGHTS_V2\n0 -1 {mouse}\n")))
                throw new Exception("Mouse-only headlight binding lost its versioned wire row.");
            if (mouse == 0 && store.WriteNativeBinding(session, true) != null)
                throw new Exception("Unassigned headlight input wrote a binding.");
        }

        var launch = new JsonObject
        {
            ["native"] = new JsonObject
            {
                ["runtime_environment"] = new JsonObject { ["MW34_HEADLIGHT_BINDINGS"] = "original" }
            }
        };
        var original = launch.ToJsonString();
        var wire = File.ReadAllText(wirePath);
        try
        {
            store.PrepareLaunch(launch, session, true);
            throw new Exception("D7VK accepted an enabled headlight mouse binding.");
        }
        catch (InvalidDataException error) when (error.Message.Contains("D7VK")) { }
        if (launch.ToJsonString() != original || File.ReadAllText(wirePath) != wire)
            throw new Exception("D7VK rejection changed the headlight projection.");

        store.PrepareLaunch(launch, session, false);
        if (launch["native"]["runtime_environment"]["MW34_HEADLIGHT_BINDINGS"].GetValue<string>() != "" ||
            store.WriteNativeBinding(session, false) != null || File.ReadAllText(wirePath) != wire)
            throw new Exception("Disabled mouse headlights changed the wire file.");

        foreach (var invalid in new[]
        {
            new HeadlightBinding { Mouse = -1 }, new HeadlightBinding { Mouse = 8 }, new HeadlightBinding { Version = 2 }
        })
        {
            try { store.Save(invalid); throw new Exception("Invalid headlight binding was saved."); }
            catch (InvalidDataException) { }
            if (store.Load().Mouse != 7) throw new Exception("An invalid save replaced the mouse binding.");
            var valid = File.ReadAllText(jsonPath);
            File.WriteAllText(jsonPath, JsonSerializer.Serialize(invalid));
            try { store.Load(); throw new Exception("Invalid headlight JSON was loaded."); }
            catch (InvalidDataException) { }
            finally { File.WriteAllText(jsonPath, valid); }
        }
    }
}
