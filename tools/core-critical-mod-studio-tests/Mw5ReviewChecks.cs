using System.IO;
using System.Buffers.Binary;
using System.Numerics;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Runtime.CompilerServices;
using CoreCriticalModStudio.Core;
using CUE4Parse.UE4.Assets.Exports.SkeletalMesh;
using CUE4Parse.UE4.Assets.Exports.StaticMesh;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.Meshes;
using CUE4Parse.UE4.Objects.RenderCore;
using CUE4Parse_Conversion.Meshes.PSK;

// Literal-authored geometry and containers only. No original media is used here.
internal static class Mw5ReviewChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static void Refuses<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { return; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }

    internal static void Run()
    {
        foreach (var transform in new[] { Matrix4x4.Identity,
            Matrix4x4.CreateScale(1, 2, 3), Matrix4x4.CreateScale(1, -2, 3) })
        {
            // An authored UE clockwise +Z face; this tests the sign, not index counts.
            var positions = new[] { Vector3.Zero, new Vector3(0, 100, 0), new Vector3(100, 0, 0) }
                .Select(p => Vector3.Transform(Mw5NeutralGlb.ConvertUePoint(p.X, p.Y, p.Z), transform)).ToArray();
            Matrix4x4.Invert(transform, out var inverse);
            var normal = Vector3.TransformNormal(Mw5NeutralGlb.ConvertUeNormal(0, 0, 1), Matrix4x4.Transpose(inverse));
            var face = Mw5DonorExtractor.ConvertFace(0, 1, 2, transform);
            Require(Vector3.Dot(Vector3.Cross(positions[face[1]] - positions[face[0]],
                positions[face[2]] - positions[face[0]]), normal) > 0,
                "F1/F2: Converted UE face must agree with vertex normals, including a mirrored attachment.");
        }
        Mw5DonorExtractor.RequireSourceLod0(true, false, "authored");
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.RequireSourceLod0(true, true, "skipped"));
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.RequireSourceLod0(false, false, "missing"));
        Require(Mw5DonorExtractor.MaterialFallbackNote(true, false, false)?.Contains("fallback") == true,
            "F8: A resolved material with zero textures must report its plain fallback.");
        Require(Mw5DonorExtractor.MaterialFallbackNote(true, true, false)?.Contains("albedo") == true,
            "F8: Raw masks without albedo must report an omission.");
        // The names MW5's own body material has. Alphabetically, the damage map comes first.
        string[] bodyMaps = ["DamageNormal", "DirtNormalMap", "MetalDetailNormalMap", "NormalMap",
            "PaintDetailNormalMap"];
        Require(Mw5DonorExtractor.ChooseSurfaceNormal(bodyMaps) == "NormalMap",
            "The mech would wear its damage map instead of its own normal map.");
        Require(Mw5DonorExtractor.ChooseSurfaceNormal(["DamageNormal", "WindowNormal"]) == "WindowNormal",
            "A window's normal map was not found.");
        Require(Mw5DonorExtractor.ChooseSurfaceNormal(["DamageNormal"]) is null,
            "A damage map alone must not stand in for the surface.");
        // MW5's own maps decode to the last of these.
        foreach (var pixels in new[] { SkiaSharp.SKColorType.Rgba8888, SkiaSharp.SKColorType.Bgra8888, SkiaSharp.SKColorType.Rgb888x })
        using (var map = new SkiaSharp.SKBitmap(2, 1, pixels,
            pixels == SkiaSharp.SKColorType.Rgb888x ? SkiaSharp.SKAlphaType.Opaque : SkiaSharp.SKAlphaType.Unpremul))
        {
            map.SetPixel(0, 0, new SkiaSharp.SKColor(10, 20, 250));
            map.SetPixel(1, 0, new SkiaSharp.SKColor(128, 255, 130));
            Mw5DonorExtractor.PointGreenUp(map);
            Require(map.GetPixel(0, 0) == new SkiaSharp.SKColor(10, 235, 250)
                && map.GetPixel(1, 0) == new SkiaSharp.SKColor(128, 0, 130),
                "Only green may change when a normal map is turned.");
        }
        Mw5PackageProvider.RequireExportCount(4096, "authored");
        Refuses<InvalidDataException>(() => Mw5PackageProvider.RequireExportCount(4097, "metadata"));
        Refuses<ArgumentException>(() => DonorInstallDiscovery.RequireLocalDrive(DriveType.Network));
        DonorInstallDiscovery.RequireLocalDrive(DriveType.Fixed);
        var records = DonorInstallDiscovery.ReadGamingServicesRecords(["MW5Mercs_Authored", "Other"],
            id => id == "MW5Mercs_Authored" ? @"\\?\C:\Authored\MW5" : null);
        Require(records.Count == 1 && records[0].InstallPath == @"C:\Authored\MW5",
            "F10: Gaming Services package value names must resolve AppModel Path, removing extended DOS prefix.");
        CheckComponentTransforms();
        CheckCancelledRequestCleanup();
        CheckForwardEvidence();
        var variants = Mw5DonorCatalog.BuildVariantsFromPaths([
            "MW5Mercs/Content/Objects/Mechs/Authored/MDA/TST-A_MDA.uasset",
            "MW5Mercs/Content/Objects/Mechs/Authored/Model/Cockpit/Authored_SKM.uasset",
            "MW5Mercs/Content/UI/Textures/Battlemechs/Authored_UIX.uasset",
            "MW5Mercs/Content/Objects/Mechs/FACTION/Grouped/MDA/TST-C_MDA.uasset",
            "MW5Mercs/Content/Objects/Mechs/FACTION/Grouped/Model/Cockpit/Grouped_SKM.uasset",
            "MW5Mercs/Content/Objects/Mechs/Other/MDA/TST-B_MDA.uasset",
            "MW5Mercs/Content/Objects/Mechs/Other/Model/Body/Other_SKM.uasset"
        ], CancellationToken.None);
        Require(variants.Count == 3 && variants[0].CockpitAvailable && variants[0].ThumbnailPath is not null
            && variants[1].Chassis == "Grouped" && variants[1].CockpitAvailable
            && !variants[2].CockpitAvailable && variants[2].ThumbnailPath is null,
            "F11: Actual catalog matching must retain chassis, variants, cockpit availability and thumbnail bindings.");
        Require(Mw5DonorExtractor.ChassisNamespaceToken(variants[1].Id) == "/Objects/Mechs/FACTION/Grouped/",
            "Grouped chassis primary-asset lookup must preserve its full category namespace across DLC roots.");
        Require(Mw5DonorExtractor.ResolveOptionalCockpit<string>(false,
            () => throw new FileNotFoundException("unselected cockpit")) is null,
            "F13: An unselected cockpit reference must not be resolved.");
        Refuses<FileNotFoundException>(() => Mw5DonorExtractor.ResolveOptionalCockpit<string>(true,
            () => throw new FileNotFoundException("selected cockpit")));
        Require(Mw5DonorExtractor.GeometryOmissions(2, 2, true, true).Count == 4,
            "F8: Static and skeletal geometry must report every omitted channel and LOD.");
        CheckParameterParsers();
        CheckParameterListRules();
        CheckInstanceParameterListRules();
        CheckFinishedColourMapSelection();
        CheckTextureParameterListRules();
    }

    // Review faults on the #1410 parameter path: a repeated name inside one
    // parameter list refuses while a child overriding its parent (a separate
    // list) still works, only new names count against the 128 limit, the scene
    // itself no longer leaves the extractor frame, and parameter names follow
    // one rule on both sides of the bridge.
    private static void CheckParameterListRules()
    {
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var collect = contextType.GetMethod("CollectParameterEntries", BindingFlags.NonPublic | BindingFlags.Static)!;
        var delegateType = contextType.GetNestedType("ParseParameterValue", BindingFlags.NonPublic)!;
        var parseScalar = contextType.GetMethod("ParseScalarParameter", BindingFlags.NonPublic | BindingFlags.Static)!;
        var parse = Delegate.CreateDelegate(delegateType, parseScalar);

        object? InvokeCollect(JsonNode? array, Dictionary<string, Mw5MaterialParameter> target)
        {
            try { return collect.Invoke(null, [array, target, parse, "authored"]); }
            catch (TargetInvocationException ex) when (ex.InnerException is not null) { throw ex.InnerException; }
        }

        // Two entries with the same name in one list refuse.
        Refuses<InvalidDataException>(() => InvokeCollect(JsonNode.Parse("""
            [
              {"ParameterName":"WearAmount","Value":0.5},
              {"ParameterName":"WearAmount","Value":0.9}
            ]
            """), new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase)));

        // A child list overriding the parent's name is a separate list and still works.
        var merged = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);
        InvokeCollect(JsonNode.Parse("""[{"ParameterName":"WearAmount","Value":0.5}]"""), merged);
        InvokeCollect(JsonNode.Parse("""[{"ParameterName":"WearAmount","Value":0.9}]"""), merged);
        Require(merged.Count == 1 && Math.Abs(merged["WearAmount"].Value[0] - 0.9) < 1e-12,
            "R6: A child instance must still override its parent's parameter by name.");

        // 128 inherited names plus one override pass; one more new name refuses.
        var full = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);
        var seed = new JsonArray();
        for (int i = 0; i < Mw5NeutralGlb.MaxMaterialParameters; i++)
            seed.Add(new JsonObject { ["ParameterName"] = $"P{i}", ["Value"] = 0.0 });
        InvokeCollect(seed, full);
        InvokeCollect(JsonNode.Parse("""[{"ParameterName":"P0","Value":1.0}]"""), full);
        Require(full.Count == Mw5NeutralGlb.MaxMaterialParameters && Math.Abs(full["P0"].Value[0] - 1.0) < 1e-12,
            "R7: Overriding one of 128 inherited names must not hit the parameter limit.");
        Refuses<InvalidDataException>(() => InvokeCollect(
            JsonNode.Parse("""[{"ParameterName":"BrandNew","Value":1.0}]"""), full));

        // The exterior scene must not be returned to the caller; only a small
        // material-parameter copy leaves the frame.
        var writeExterior = contextType.GetMethod("WriteExteriorScene", BindingFlags.Public | BindingFlags.Instance)!;
        Require(writeExterior.ReturnType.IsGenericType
            && writeExterior.ReturnType.GetGenericArguments().All(t => t != typeof(Mw5NeutralScene)),
            "R2: WriteExteriorScene must return a material-parameter copy, not the scene itself.");
        var writeCockpit = contextType.GetMethod("WriteCockpitScene", BindingFlags.Public | BindingFlags.Instance)!;
        Require(writeCockpit.ReturnType.IsGenericType
            && writeCockpit.ReturnType.GetGenericArguments().All(t => t != typeof(Mw5NeutralScene))
            && writeCockpit.ReturnType.GetGenericArguments().Contains(typeof(JsonObject)),
            "R2: WriteCockpitScene must return a material-parameter copy, not the scene itself.");

        // One name rule on both sides: trimmed; control characters refused.
        var requireName = contextType.GetMethod("RequireParameterName", BindingFlags.NonPublic | BindingFlags.Static)!;
        object? InvokeName(string raw)
        {
            try { return requireName.Invoke(null, [raw, "authored"]); }
            catch (TargetInvocationException ex) when (ex.InnerException is not null) { throw ex.InnerException; }
        }
        Require((string)InvokeName("  Padded Color  ")! == "Padded Color",
            "R13: Parameter names are trimmed on both sides of the bridge.");
        Require((string)InvokeName("Color X")! == "Color X",
            "R13: A non-breaking space (U+00A0, not a control character) passes on both sides.");
        Refuses<InvalidDataException>(() => InvokeName("bad\nname"));
        Refuses<InvalidDataException>(() => InvokeName("\u001cColor"));
        Refuses<InvalidDataException>(() => InvokeName(string.Concat(Enumerable.Repeat("\U0001f600", 65))));
        Require((string)InvokeName("\u0085Color\u00a0")! == "Color",
            "Name trimming must match Python's explicit .NET whitespace set.");
    }

    private static void CheckFinishedColourMapSelection()
    {
        Require(Mw5DonorExtractor.ChooseFinishedColourMap(["Albedo", "BaseColor"]) == "BaseColor"
            && Mw5DonorExtractor.ChooseFinishedColourMap(["BaseColor", "Albedo"]) == "BaseColor",
            "Finished colour maps must prefer exact BaseColor independently of order.");
        Require(Mw5DonorExtractor.ChooseFinishedColourMap(["Albedo", "Diffuse"]) is null,
            "Several finished maps without exact BaseColor must remain unbound.");
        Require(Mw5DonorExtractor.ChooseFinishedColourMap(["Albedo"]) == "Albedo",
            "A unique finished map must remain usable.");
    }

    private static void CheckInstanceParameterListRules()
    {
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var collect = contextType.GetMethod("CollectMaterialParameterArray", BindingFlags.NonPublic | BindingFlags.Static)!;
        var delegateType = contextType.GetNestedType("ParseParameterValue", BindingFlags.NonPublic)!;
        var parse = Delegate.CreateDelegate(delegateType,
            contextType.GetMethod("ParseScalarParameter", BindingFlags.NonPublic | BindingFlags.Static)!);
        var omitted = new List<string>();
        void Collect(JsonNode? array, Dictionary<string, Mw5MaterialParameter> target)
        {
            try { collect.Invoke(null, [array, target, parse, "authored-instance", omitted]); }
            catch (TargetInvocationException ex) when (ex.InnerException is not null) { throw ex.InnerException; }
        }

        var target = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase);
        Refuses<InvalidDataException>(() => Collect(JsonNode.Parse("""
            [{"ParameterInfo":{"Name":"WearAmount"},"ParameterValue":0.5},
             {"ParameterInfo":{"Name":"WearAmount","Association":"GlobalParameter"},"ParameterValue":0.9}]
            """), target));
        target.Clear();
        Collect(JsonNode.Parse("""
            [{"ParameterInfo":{"Name":"WearAmount"},"ParameterValue":null},
             {"ParameterInfo":{"Name":"WearAmount","Association":0},"ParameterValue":0.9},
             {"ParameterInfo":{"Name":"WearAmount","Association":"LayerParameter","Index":1},"ParameterValue":0.1},
             {"ParameterInfo":{"Name":"WearAmount","Association":"BlendParameter","Index":2},"ParameterValue":0.2}]
            """), target);
        Require(target.Count == 1 && target["WearAmount"].Value[0] == 0.9
            && omitted.Count == 2 && omitted[0].Contains("LayerParameter") && omitted[1].Contains("BlendParameter"),
            "Instance placeholders do not collide; layer/blend values are omitted and named.");

        omitted.Clear();
        target.Clear();
        target["WearAmount"] = new Mw5MaterialParameter("WearAmount", "vector", [0.1, 0.2, 0.3, 1.0]);
        Collect(JsonNode.Parse("""[{"ParameterInfo":{"Name":"WearAmount"},"ParameterValue":0.9}]"""), target);
        Require(omitted.Count == 1 && omitted[0].Contains("both a vector and a scalar"),
            "A value replaced by another kind of value with the same name is not reported.");

        // A skin's own values go through another method, which must report the same.
        omitted.Clear();
        target.Clear();
        target["WearAmount"] = new Mw5MaterialParameter("WearAmount", "vector", [0.1, 0.2, 0.3, 1.0]);
        contextType.GetMethod("CollectParameterEntries", BindingFlags.NonPublic | BindingFlags.Static)!.Invoke(null,
            [JsonNode.Parse("""[{"ParameterName":"WearAmount","Value":0.9}]"""), target, parse, "authored-skin", omitted]);
        Require(omitted.Count == 1 && omitted[0].Contains("both a vector and a scalar") && target["WearAmount"].Kind == "scalar",
            "A skin value replaced by another kind of value with the same name is not reported.");

        target.Clear();
        var inherited = new JsonArray();
        for (int index = 0; index < Mw5NeutralGlb.MaxMaterialParameters; index++)
            inherited.Add(new JsonObject
            {
                ["ParameterInfo"] = new JsonObject { ["Name"] = $"P{index}" }, ["ParameterValue"] = 0.0
            });
        Collect(inherited, target);
        Collect(JsonNode.Parse("""[{"ParameterInfo":{"Name":"P0"},"ParameterValue":1.0}]"""), target);
        Require(target.Count == 128 && target["P0"].Value[0] == 1.0,
            "An instance child can override one of 128 inherited names.");
        Refuses<InvalidDataException>(() => Collect(JsonNode.Parse(
            """[{"ParameterInfo":{"Name":"New"},"ParameterValue":1.0}]"""), target));
    }

    private static void CheckTextureParameterListRules()
    {
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var collect = contextType.GetMethod("CollectTextureParameterArray", BindingFlags.NonPublic | BindingFlags.Static)!;
        Func<JsonNode?, string, Mw5DonorExtractor.PackageRef?> parse = (node, _) =>
            node is null || node.ToString() == "None" ? null
                : new Mw5DonorExtractor.PackageRef(node.GetValue<string>(), null, null);
        foreach (var instance in new[] { false, true })
        {
            var target = new Dictionary<string, Mw5DonorExtractor.PackageRef>(StringComparer.OrdinalIgnoreCase);
            var omitted = new List<string>();
            JsonObject Entry(string name, string? value, string? association = null) => instance
                ? new JsonObject
                {
                    ["ParameterInfo"] = new JsonObject { ["Name"] = name, ["Association"] = association, ["Index"] = 1 },
                    ["ParameterValue"] = value
                }
                : new JsonObject { ["ParameterName"] = name, ["Value"] = value };
            void Collect(JsonArray entries)
            {
                try { collect.Invoke(null, [entries, target, "authored-textures", instance, omitted, parse]); }
                catch (TargetInvocationException ex) when (ex.InnerException is not null) { throw ex.InnerException; }
            }
            Refuses<InvalidDataException>(() => Collect(new JsonArray(
                Entry("RGBPaintMask", "first"), Entry("RGBPaintMask", "second"))));
            target.Clear();
            Collect(new JsonArray(Entry(" RGBPaintMask ", null), Entry("RGBPaintMask", "None"),
                Entry(" RGBPaintMask ", "first")));
            Collect(new JsonArray(Entry("RGBPaintMask", "second")));
            Require(target.Count == 1 && target["RGBPaintMask"].PackagePath == "second",
                "Skin and instance texture collectors trim names, ignore unset values and retain child overrides.");
            if (instance)
            {
                Collect(new JsonArray(Entry("RGBPaintMask", "layer", "LayerParameter"),
                    Entry("RGBPaintMask", "blend", "BlendParameter")));
                Require(target["RGBPaintMask"].PackagePath == "second" && omitted.Count == 2
                    && omitted.All(note => note.Contains("RGBPaintMask")),
                    "Layer/blend texture parameters are left out and reported by name.");
            }
        }
    }

    // Issue #1410: the game's own paint parameters must be carried, bounded, by name.
    private static void CheckParameterParsers()
    {
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var parseVector = contextType.GetMethod("ParseVectorParameter", BindingFlags.NonPublic | BindingFlags.Static)!;
        var parseScalar = contextType.GetMethod("ParseScalarParameter", BindingFlags.NonPublic | BindingFlags.Static)!;
        var parseSwitch = contextType.GetMethod("ParseSwitchParameter", BindingFlags.NonPublic | BindingFlags.Static)!;
        var requireName = contextType.GetMethod("RequireParameterName", BindingFlags.NonPublic | BindingFlags.Static)!;

        var vector = (Mw5MaterialParameter)parseVector.Invoke(null,
            ["PrimaryColor", JsonNode.Parse("{\"R\":0.1,\"G\":0.2,\"B\":0.3,\"A\":1.0}"), "authored"])!;
        Require(vector.Kind == "vector" && vector.Value.Count == 4 && Math.Abs(vector.Value[0] - 0.1) < 1e-12
            && Math.Abs(vector.Value[3] - 1.0) < 1e-12,
            "C1: Vector parameter must parse R/G/B/A into four ordered values.");
        var scalar = (Mw5MaterialParameter)parseScalar.Invoke(null,
            ["WearAmount", JsonNode.Parse("0.5"), "authored"])!;
        Require(scalar.Kind == "scalar" && scalar.Value.Count == 1 && Math.Abs(scalar.Value[0] - 0.5) < 1e-12,
            "C1: Scalar parameter must parse one number.");
        var toggle = (Mw5MaterialParameter)parseSwitch.Invoke(null,
            ["UsePaint", JsonNode.Parse("true"), "authored"])!;
        Require(toggle.Kind == "switch" && toggle.Value.Count == 1 && toggle.Value[0] == 1.0,
            "C1: Switch parameter must parse a boolean into 0/1.");

        // Wrong shapes refuse with the parameter name in the message. Reflection
        // wraps the throw in TargetInvocationException, so unwrap before matching.
        object? Invoke(MethodInfo method, params object?[] args)
        {
            try { return method.Invoke(null, args); }
            catch (TargetInvocationException ex) when (ex.InnerException is not null)
            {
                throw ex.InnerException;
            }
        }
        foreach (var bad in new[] { "{\"r\":0.1}", "[0.1,0.2,0.3,1.0]", "\"red\"", "null" })
            Refuses<InvalidDataException>(() => Invoke(parseVector, "BrokenColor", JsonNode.Parse(bad), "authored"));
        Refuses<InvalidDataException>(() => Invoke(parseScalar, "Wear", JsonNode.Parse("\"lots\""), "authored"));
        Refuses<InvalidDataException>(() => Invoke(parseSwitch, "UsePaint", JsonNode.Parse("1"), "authored"));
        Refuses<InvalidDataException>(() => Invoke(parseScalar, "Huge", JsonNode.Parse("1e30"), "authored"));
        Refuses<InvalidDataException>(() => Invoke(requireName, "bad\nname", "authored"));
        Refuses<InvalidDataException>(() => Invoke(requireName, "", "authored"));
        foreach (var name in new[] { "PrimaryColor", "Paint Color 1 (Base)" })
            Require((string)Invoke(requireName, name, "authored")! == name,
                "C1: A readable parameter name must pass unchanged: MW5 uses spaces and brackets too.");

        // The GLB writer enforces arity, kind, duplicates, magnitude and the count bound.
        var good = new Mw5NeutralMaterial("m", "slot", null, null, null, [], null,
            [new Mw5MaterialParameter("PrimaryColor", "vector", new[] { 0.1, 0.2, 0.3, 1.0 }),
             new Mw5MaterialParameter("WearAmount", "scalar", new[] { 0.5 }),
             new Mw5MaterialParameter("UsePaint", "switch", new[] { 1.0 })]);
        Require(Mw5NeutralGlb.RequireValidParameters(good).Count == 3,
            "C1: Valid parameters must pass validation in stable order.");
        Refuses<InvalidDataException>(() => Mw5NeutralGlb.RequireValidParameters(good with
        {
            Parameters = [new Mw5MaterialParameter("PrimaryColor", "vector", new[] { 0.1, 0.2, 0.3 })]
        }));
        Refuses<InvalidDataException>(() => Mw5NeutralGlb.RequireValidParameters(good with
        {
            Parameters = [new Mw5MaterialParameter("P", "colour", new[] { 1.0 })]
        }));
        Refuses<InvalidDataException>(() => Mw5NeutralGlb.RequireValidParameters(good with
        {
            Parameters = [new Mw5MaterialParameter("P", "scalar", new[] { 1.0 }),
                          new Mw5MaterialParameter("p", "scalar", new[] { 2.0 })]
        }));
        Refuses<InvalidDataException>(() => Mw5NeutralGlb.RequireValidParameters(good with
        {
            Parameters = [new Mw5MaterialParameter("S", "switch", new[] { 2.0 })]
        }));
        var tooMany = Enumerable.Range(0, Mw5NeutralGlb.MaxMaterialParameters + 1)
            .Select(i => new Mw5MaterialParameter($"P{i}", "scalar", new[] { 0.0 })).ToList();
        Refuses<InvalidDataException>(() => Mw5NeutralGlb.RequireValidParameters(good with { Parameters = tooMany }));

        // The written GLB must carry the parameters in material extras, bounded.
        var scene = new Mw5NeutralScene("authored", [new Mw5NeutralJoint("root", -1,
            Vector3.Zero, Quaternion.Identity, Vector3.One)], [],
            [good],
            [new Mw5NeutralImage("raw", "m", "other", "RawMask", Convert.FromBase64String(
                "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg=="))],
            [new Mw5NeutralPrimitive("p", 0,
                [new Mw5NeutralVertex(Vector3.Zero, Vector3.UnitZ, Vector2.Zero, 0, 0, 0, 0, 1, 0, 0, 0),
                 new Mw5NeutralVertex(Vector3.UnitX, Vector3.UnitZ, Vector2.UnitX, 0, 0, 0, 0, 1, 0, 0, 0),
                 new Mw5NeutralVertex(Vector3.UnitY, Vector3.UnitZ, Vector2.UnitY, 0, 0, 0, 0, 1, 0, 0, 0)],
                [0u, 1u, 2u])],
            []);
        var path = Path.Combine(Path.GetTempPath(), "Mw5Params-" + Guid.NewGuid().ToString("N") + ".glb");
        try
        {
            Mw5NeutralGlb.Write(scene, path);
            var bytes = File.ReadAllBytes(path);
            var jsonLength = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(12, 4));
            var doc = JsonNode.Parse(bytes.AsSpan(20, jsonLength))!.AsObject();
            var extras = doc["materials"]!.AsArray()[0]!["extras"]!.AsObject();
            Require(extras["vectorParameters"]!.AsArray().Single(p => p!["name"]!.GetValue<string>() == "PrimaryColor")!["value"]!.AsArray().Count == 4,
                "C1: GLB extras must carry the vector parameter with four values.");
            Require(extras["scalarParameters"]!.AsArray().Single(p => p!["name"]!.GetValue<string>() == "WearAmount") is not null
                && extras["switchParameters"]!.AsArray().Single(p => p!["name"]!.GetValue<string>() == "UsePaint") is not null,
                "C1: GLB extras must carry scalar and switch parameters.");
        }
        finally
        {
            if (File.Exists(path)) File.Delete(path);
        }
    }

    private static void CheckForwardEvidence()
    {
        var joints = new[]
        {
            new Mw5NeutralJoint("Torso_Front_DM0", -1, Vector3.Zero, Quaternion.Identity, Vector3.One),
            new Mw5NeutralJoint("Torso_Rear_DM0", -1, Vector3.Zero, Quaternion.Identity, Vector3.One)
        };
        Mw5NeutralScene Scene(Matrix4x4 transform)
        {
            var primitives = new List<Mw5NeutralPrimitive>();
            for (ushort side = 0; side < 2; side++)
            {
                var offset = (side == 0 ? 2 : -2) * Vector3.UnitX;
                var vertices = new[] { offset, offset + Vector3.UnitY, offset + Vector3.UnitZ }
                    .Select(position => new Mw5NeutralVertex(Vector3.Transform(position, transform), Vector3.UnitX,
                        Vector2.Zero, side, 0, 0, 0, 1, 0, 0, 0)).ToArray();
                primitives.Add(new Mw5NeutralPrimitive("authored_" + side, 0, vertices, [0u, 1u, 2u]));
            }
            return new Mw5NeutralScene("authored", joints, [], [], [], primitives, []);
        }
        Require(Mw5DonorExtractor.EstablishForwardAxis(Scene(Matrix4x4.Identity)) == "+X",
            "S1: Paired front/rear geometry must establish +X even when bone pivots coincide.");
        Require(Mw5DonorExtractor.EstablishForwardAxis(Scene(Matrix4x4.CreateRotationY(MathF.PI / 2))) == "-Z",
            "S1: Forward evidence must follow actual geometry, not a hard-coded chassis axis.");
        Require(Mw5DonorExtractor.EstablishForwardAxis(Scene(Matrix4x4.CreateRotationY(MathF.PI / 4))) is null,
            "S1: Ambiguous diagonal forward direction must remain unverified.");
        Require(Mw5DonorExtractor.EstablishForwardAxis(Scene(Matrix4x4.Identity) with { SkinnedPrimitives = [] }) is null,
            "S1: No paired geometry must not inherit the generic file-import -Z assumption.");
    }

    private static void CheckCancelledRequestCleanup()
    {
        var parent = Path.Combine(Path.GetTempPath(), "Mw5Cleanup-" + Guid.NewGuid().ToString("N"));
        var scratch = Path.Combine(parent, "request");
        var stage = Path.Combine(scratch, ".donor-mw5-staging-authored");
        Directory.CreateDirectory(stage);
        File.WriteAllText(Path.Combine(parent, "preserve.txt"), "unrelated");
        var handle = new FileStream(Path.Combine(stage, "copy.glb"), FileMode.Create, FileAccess.Write, FileShare.None);
        var release = Task.Run(async () => { await Task.Delay(150); handle.Dispose(); });
        try
        {
            DonorImportFlow.RemoveOwnedRequestAsync(scratch).GetAwaiter().GetResult();
            Require(!Directory.Exists(scratch) && File.ReadAllText(Path.Combine(parent, "preserve.txt")) == "unrelated",
                "F12: Cancel cleanup must remove delayed child staging handles while preserving siblings.");
        }
        finally
        {
            release.GetAwaiter().GetResult();
            if (Directory.Exists(parent)) Directory.Delete(parent, true);
        }
    }

    private static void CheckComponentTransforms()
    {
        var exports = JsonNode.Parse("""
            [
              {"Name":"Scene"},
              {"Name":"Mesh","Properties":{"AttachParent":{"ObjectPath":"Authored.0"},
                "RelativeRotation":{"Yaw":-90},"RelativeScale3D":{"X":0.5,"Y":0.5,"Z":0.5}}},
              {"Name":"Camera","Properties":{"AttachParent":{"ObjectPath":"Authored.0"},
                "RelativeLocation":{"X":100}}},
              {"Name":"Glass","Properties":{"AttachParent":{"ObjectPath":"Authored.1"},"AttachSocketName":"eye"}}
            ]
            """)!.AsArray();
        var root = exports[0]!.AsObject();
        var mesh = exports[1]!.AsObject();
        var camera = exports[2]!.AsObject();
        var glass = exports[3]!.AsObject();
        var sockets = new Dictionary<string, Matrix4x4> { ["eye"] = Matrix4x4.CreateTranslation(0, 1, 0) };
        var mainWorld = Mw5DonorExtractor.ResolveComponentWorld(exports, mesh, root, mesh, sockets, "Authored.uasset");
        var cameraWorld = Mw5DonorExtractor.ResolveComponentWorld(exports, camera, root, mesh, sockets, "Authored.uasset");
        Require(Vector3.Distance(cameraWorld.Translation, Vector3.UnitX) < 1e-6f,
            "F3: A sibling camera must retain its own parent space.");
        var glassWorld = Mw5DonorExtractor.ResolveComponentWorld(exports, glass, root, mesh, sockets, "Authored.uasset");
        Require(Vector3.Distance(glassWorld.Translation,
            Vector3.Transform(Vector3.UnitY, mainWorld)) < 1e-6f,
            "F3: Glass must include the main component transform and socket transform.");
        glass["Properties"]!["AttachSocketName"] = "missing";
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.ResolveComponentWorld(exports, glass, root, mesh, sockets, "Authored.uasset"));
        camera["Properties"]!["AttachParent"] = new JsonObject { ["ObjectPath"] = "Authored.2" };
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.ResolveComponentWorld(exports, camera, root, mesh, sockets, "Authored.uasset"));
        camera["Properties"]!.AsObject().Remove("AttachParent");
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.ResolveComponentWorld(exports, camera, root, mesh, sockets, "Authored.uasset"));
        exports.Add(JsonNode.Parse("""{"Type":"SCS_Node","Properties":{"ComponentTemplate":{"ObjectPath":"Authored.2"},"ParentComponentOrVariableName":"Mesh"}}"""));
        Require(Vector3.Distance(Mw5DonorExtractor.ResolveComponentWorld(exports, camera, root, mesh, sockets, "Authored.uasset").Translation,
            Vector3.Transform(Vector3.UnitX, mainWorld)) < 1e-6f,
            "F3: Cooked SCS parent names must resolve.");
    }

    internal static void RunEnabledProvider(string root)
    {
        Directory.CreateDirectory(root);
        var paks = Path.Combine(root, "MW5Mercs", "Content", "Paks");
        Directory.CreateDirectory(paks);
        var bin = Path.Combine(root, "MW5Mercs", "Binaries", "Win64");
        Directory.CreateDirectory(bin);
        var receipt = Path.Combine(bin, "MechWarrior-Win64-Shipping.target");
        File.WriteAllText(receipt, """{"Version":{"MajorVersion":4,"MinorVersion":26,"PatchVersion":2}}""");
        var pak = Path.Combine(paks, "authored.pak");
        WriteEmptyPak(pak);
        var install = DonorInstallDiscovery.Validate(root);
        using (var provider = new Mw5PackageProvider(install))
        {
            CheckMeshAssembly(provider, root);
            CheckSkinOverrideMaterialMerge(provider, root);
            using var writer = new FileStream(pak, FileMode.Open, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete);
            using var cancel = new CancellationTokenSource();
            cancel.Cancel();
            Refuses<OperationCanceledException>(() => provider.RunOperation(cancel.Token, () => 1));
            Require(provider.RunOperation(CancellationToken.None, () => 2) == 2,
                "F5: Cancellation must not poison the next thumbnail operation.");
            Refuses<InvalidDataException>(() => provider.RunOperation<int>(CancellationToken.None,
                () => throw new InvalidDataException("authored bad thumbnail")));
            var previousFatal = CUE4Parse.Globals.FatalObjectSerializationErrors;
            provider.RunOperation(CancellationToken.None, () =>
            {
                Require(CUE4Parse.Globals.FatalObjectSerializationErrors, "F7: Selected export errors must be fatal.");
                typeof(Mw5PackageProvider).GetField("_readCount", BindingFlags.Instance | BindingFlags.NonPublic)!.SetValue(provider, 4096);
                return 1;
            });
            provider.RunOperation(CancellationToken.None, () =>
            {
                Require((int)typeof(Mw5PackageProvider).GetField("_readCount", BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(provider)! == 0,
                    "F5: Read budgets must reset for the next operation.");
                return 1;
            });
            Require(CUE4Parse.Globals.FatalObjectSerializationErrors == previousFatal, "F7: Fatal decode setting leaked.");
            var stamp = File.GetLastWriteTimeUtc(pak);
            File.SetLastWriteTimeUtc(pak, stamp.AddSeconds(1));
            Refuses<IOException>(() => provider.RunOperation(CancellationToken.None, () => 1));
            File.SetLastWriteTimeUtc(pak, stamp);
            Refuses<IOException>(() => provider.RunOperation(CancellationToken.None, () => 1));
        }
        using var catalog = Mw5DonorCatalog.Open(install);
        Require(catalog.Variants.Count == 0, "F11: Empty authored provider must build an empty catalog.");
        Require(catalog.ReadThumbnail(new Mw5DonorVariant("Authored", "TST-A", "authored", false, null)) is null,
            "F11: A missing thumbnail must not trigger asset decoding.");
        var output = root + "-extract-never-published";
        Refuses<KeyNotFoundException>(() => Mw5DonorExtractor.Extract(
            new Mw5DonorSelection(root, "missing", catalog.BuildId, false), output));
        Require(!Directory.Exists(output), "F11: Failed extraction created output.");
        File.WriteAllText(receipt, """{"Version":{"MajorVersion":4,"MinorVersion":26,"PatchVersion":3}}""");
        using (var changedCatalog = Mw5DonorCatalog.Open(install))
            Refuses<InvalidOperationException>(() => Mw5DonorCatalog.RequireMatchingBuild(catalog.BuildId, changedCatalog.BuildId));
        File.WriteAllText(receipt, """{"Version":{"MajorVersion":4,"MinorVersion":27,"PatchVersion":0}}""");
        Refuses<NotSupportedException>(() => _ = new Mw5PackageProvider(install));
    }

    private static void CheckMeshAssembly(Mw5PackageProvider provider, string root)
    {
        // Exercise the actual private assembly loops with literal CUE mesh records.
        // Reflection keeps fixture-only constructors out of the shipping API.
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var materialType = typeof(Mw5DonorExtractor).GetNestedType("MaterialAndTextureBuilder", BindingFlags.NonPublic)!;
        var context = Activator.CreateInstance(contextType,
            [provider, new Mw5DonorVariant("Authored", "TST-A", "authored", true, null), true, CancellationToken.None])!;
        var materials = Activator.CreateInstance(materialType, [context])!;
        var section = (CMeshSection)RuntimeHelpers.GetUninitializedObject(typeof(CMeshSection));
        section.MaterialIndex = 0; section.MaterialName = "authored"; section.NumFaces = 1;
        var normal = new FPackedNormal(0x00ff8080u);
        var tangent = new FPackedNormal(0x008080ffu);
        var sourcePositions = new[] { new FVector(0, 0, 0), new FVector(0, 100, 0), new FVector(100, 0, 0) };
        var skeletalLod = new CSkelMeshLod
        {
            NumTexCoords = 2, HasNormals = true, HasTangents = true,
            Sections = new Lazy<CMeshSection[]>(() => [section]),
            Indices = new Lazy<FRawStaticIndexBuffer>(() => new FRawStaticIndexBuffer { Indices32 = [0u, 1u, 2u] }),
            VertexColors = new FColor[3],
            Verts = sourcePositions.Select(position => new CSkelMeshVertex(position, normal, tangent, new FMeshUVFloat(0, 0))).ToArray()
        };
        foreach (var vertex in skeletalLod.Verts) vertex.AddInfluence(0, 255);
        var converted = new CSkeletalMesh { LODs = [skeletalLod], RefSkeleton = [new CSkelMeshBone()] };
        foreach (var mirror in new[] { false, true })
        {
            var output = new List<Mw5NeutralPrimitive>();
            var transform = mirror ? Matrix4x4.CreateScale(1, -1, 1) : Matrix4x4.Identity;
            contextType.GetMethod("AppendSkeletalPrimitives", BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(context,
                [new USkeletalMesh(), converted, "authored", 0, transform, transform, null, null, materials, output]);
            Require(output.Count == 1 && output[0].Vertices.All(vertex => vertex.W0 == 1),
                "F11: Actual skeletal assembly lost geometry or weights.");
            var path = Path.Combine(root, mirror ? "mirrored.glb" : "skeletal.glb");
            var scene = new Mw5NeutralScene("authored", [new Mw5NeutralJoint("root", -1,
                Vector3.Zero, Quaternion.Identity, Vector3.One)], [],
                [new Mw5NeutralMaterial("authored", "authored", null, null, null, [], null, [])], [], output, []);
            Mw5NeutralGlb.Write(scene, path);
            var winding = WindingEvidence(path);
            Require(winding["agreeing"]!.GetValue<int>() == 1 && winding["opposed"]!.GetValue<int>() == 0,
                "F1/F2: Actual skeletal conversion emitted opposed winding.");
        }
        var staticLod = new CStaticMeshLod
        {
            NumTexCoords = 2, HasTangents = true, VertexColors = new FColor[3],
            Sections = skeletalLod.Sections, Indices = skeletalLod.Indices,
            Verts = sourcePositions.Select(position => new CMeshVertex(position, normal, tangent, new FMeshUVFloat(0, 0))).ToArray()
        };
        var staticOutput = (List<Mw5NeutralPrimitive>)contextType.GetMethod("ConvertStaticLodPrimitives",
            BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(context,
            [new CStaticMesh { LODs = [staticLod, staticLod] }, "authored-static", null, null, materials])!;
        var primitive = staticOutput.Single();
        var a = primitive.Vertices[(int)primitive.Indices[0]];
        var b = primitive.Vertices[(int)primitive.Indices[1]];
        var c = primitive.Vertices[(int)primitive.Indices[2]];
        Require(Vector3.Dot(Vector3.Cross(b.Position - a.Position, c.Position - a.Position), a.Normal) > 0,
            "F1: Actual static conversion emitted opposed winding.");
        var omissions = (IReadOnlyDictionary<string, (string Reason, string Context)>)contextType.GetProperty("Omissions")!.GetValue(context)!;
        Require(omissions.Values.Any(value => value.Reason.Contains("plain fallback"))
            && omissions.Keys.Any(key => key.StartsWith("static_extra_lods"))
            && omissions.Keys.Any(key => key.StartsWith("static_vertex_colors"))
            && omissions.Keys.Any(key => key.StartsWith("static_extra_uv_channels"))
            && omissions.Keys.Any(key => key.StartsWith("static_vertex_tangents")),
            "F8: Actual static conversion/material fallback omissions are incomplete.");
        var png = Convert.FromBase64String(
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==");
        var cache = (Dictionary<string, byte[]>)contextType.GetField("_decodedPngCache",
            BindingFlags.NonPublic | BindingFlags.Instance)!.GetValue(context)!;
        cache["authored"] = png;
        var imageBudget = contextType.GetField("_allocatedBudgetBytes", BindingFlags.NonPublic | BindingFlags.Instance)!;
        var geometryBudget = contextType.GetField("_cornerReservationBytes", BindingFlags.NonPublic | BindingFlags.Instance)!;
        imageBudget.SetValue(context, (long)png.Length);
        Require((long)geometryBudget.GetValue(context)! > 0, "Scene fixture must reserve real geometry before release.");
        const string omittedLayer = "Layer/blend parameter 'Color' (Association=LayerParameter, Index=1) left out.";
        var phaseScene = new Mw5NeutralScene("phase", [], [],
            [new Mw5NeutralMaterial("authored", "authored", null, null, null, [], null, [], [omittedLayer])],
            [new Mw5NeutralImage("raw", "authored", "other", "RawMask", png)], [],
            [new Mw5RigidMeshAttachment("rigid", -1, Vector3.Zero, Quaternion.Identity, Vector3.One, staticOutput)]);
        contextType.GetMethod("WriteOwnedScene", BindingFlags.NonPublic | BindingFlags.Instance)!
            .Invoke(context, [phaseScene, Path.Combine(root, "phase.glb")]);
        var phaseBytes = File.ReadAllBytes(Path.Combine(root, "phase.glb"));
        var phaseJson = JsonNode.Parse(phaseBytes.AsSpan(20,
            BinaryPrimitives.ReadInt32LittleEndian(phaseBytes.AsSpan(12, 4))))!;
        Require(phaseJson["materials"]![0]!["extras"]!["omittedParameters"]![0]!.GetValue<string>() == omittedLayer,
            "Omitted layer notes must survive GLB serialization for the final material report.");
        Require(cache.Count == 0 && (long)imageBudget.GetValue(context)! == 0
            && (long)geometryBudget.GetValue(context)! == 0,
            "Serialized scene allocations must be released before the next scene's allocation budget.");
        var preflight = contextType.GetMethod("RequireSectionCornersFit", BindingFlags.NonPublic | BindingFlags.Instance)!;
        preflight.Invoke(context, [100_000]);
        Require((long)geometryBudget.GetValue(context)! == 0,
            "Future section capacity preflight must not charge unallocated vertices during material decode.");
        // This temporary allocation fits alone, but not with the reserved scene geometry.
        Mw5DonorExtractor.RequireAllocationBudget((long)geometryBudget.GetValue(context)!, 768L * 1024 * 1024);
        contextType.GetMethod("ReserveSectionCorners", BindingFlags.NonPublic | BindingFlags.Instance)!
            .Invoke(context, [100_000]);
        Refuses<InvalidDataException>(() => Mw5DonorExtractor.RequireAllocationBudget(
            (long)geometryBudget.GetValue(context)!, 768L * 1024 * 1024));
    }

    // Issue #1410: a skin slot override (the default skin's material instance and
    // parameters) must reach the neutral material, including for weapon-style
    // meshes whose slot names come from the weapon mesh itself.
    private static void CheckSkinOverrideMaterialMerge(Mw5PackageProvider provider, string root)
    {
        var contextType = typeof(Mw5DonorExtractor).GetNestedType("ExtractionContext", BindingFlags.NonPublic)!;
        var materialType = typeof(Mw5DonorExtractor).GetNestedType("MaterialAndTextureBuilder", BindingFlags.NonPublic)!;
        var context = Activator.CreateInstance(contextType,
            [provider, new Mw5DonorVariant("Authored", "TST-A", "authored", true, null), true, CancellationToken.None])!;
        var builder = Activator.CreateInstance(materialType, [context])!;
        var getOrBuild = materialType.GetMethod("GetOrBuildMaterial", BindingFlags.Public | BindingFlags.Instance)!;
        var materials = (IReadOnlyList<Mw5NeutralMaterial>)materialType.GetProperty("Materials")!.GetValue(builder)!;

        var skinParameters = new Dictionary<string, Mw5MaterialParameter>(StringComparer.OrdinalIgnoreCase)
        {
            ["PrimaryColor"] = new Mw5MaterialParameter("PrimaryColor", "vector", new[] { 0.1, 0.2, 0.3, 1.0 }),
            ["UsePaint"] = new Mw5MaterialParameter("UsePaint", "switch", new[] { 1.0 })
        };
        var skinOverride = new Mw5DonorExtractor.SkinSlotOverride("Weapons", null,
            new Dictionary<string, Mw5DonorExtractor.PackageRef>(StringComparer.OrdinalIgnoreCase), skinParameters);

        var matIndex = (int)getOrBuild.Invoke(builder, ["Weapons", null, skinOverride])!;
        Require(matIndex == materials.Count - 1 && materials[matIndex].Parameters.Count == 2
            && materials[matIndex].Parameters.Any(p => p.Name == "PrimaryColor" && p.Kind == "vector" && p.Value.Count == 4)
            && materials[matIndex].Parameters.Any(p => p.Name == "UsePaint" && p.Kind == "switch"),
            "C2: Skin slot override parameters must reach the neutral material by slot name.");
        var omissions = (IReadOnlyDictionary<string, (string Reason, string Context)>)
            contextType.GetProperty("Omissions")!.GetValue(context)!;
        Require(omissions["material_fallback_exterior_Weapons"].Context == "exterior.Weapons",
            "Fallback entries must carry the exact scene and stable material identity.");
        contextType.GetProperty("SceneLabel")!.SetValue(context, "cockpit");
        var cockpitBuilder = Activator.CreateInstance(materialType, [context])!;
        getOrBuild.Invoke(cockpitBuilder, ["Weapons", null, skinOverride]);
        Require(omissions["material_fallback_cockpit_Weapons"].Context == "cockpit.Weapons"
            && omissions.ContainsKey("material_fallback_exterior_Weapons"),
            "A cockpit fallback must coexist with the exterior's identically named material.");
        contextType.GetProperty("SceneLabel")!.SetValue(context, "exterior");

        // A weapon-style mesh section resolves its material through the same
        // slot-name lookup when skin overrides are supplied (the weapon path).
        var section = (CMeshSection)RuntimeHelpers.GetUninitializedObject(typeof(CMeshSection));
        section.MaterialIndex = 0; section.MaterialName = "Weapons"; section.NumFaces = 1;
        var normal = new FPackedNormal(0x00ff8080u);
        var tangent = new FPackedNormal(0x008080ffu);
        var positions = new[] { new FVector(0, 0, 0), new FVector(0, 100, 0), new FVector(100, 0, 0) };
        var lod = new CSkelMeshLod
        {
            Sections = new Lazy<CMeshSection[]>(() => [section]),
            Indices = new Lazy<FRawStaticIndexBuffer>(() => new FRawStaticIndexBuffer { Indices32 = [0u, 1u, 2u] }),
            Verts = positions.Select(p => new CSkelMeshVertex(p, normal, tangent, new FMeshUVFloat(0, 0))).ToArray()
        };
        foreach (var vertex in lod.Verts) vertex.AddInfluence(0, 255);
        var converted = new CSkeletalMesh { LODs = [lod], RefSkeleton = [new CSkelMeshBone()] };
        var overrides = new Dictionary<string, Mw5DonorExtractor.SkinSlotOverride>(StringComparer.OrdinalIgnoreCase)
        {
            ["Weapons"] = skinOverride
        };
        var output = new List<Mw5NeutralPrimitive>();
        contextType.GetMethod("AppendSkeletalPrimitives", BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(context,
            [new USkeletalMesh(), converted, "weapon_1_RA1", 0, Matrix4x4.Identity, Matrix4x4.Identity,
             overrides, null, builder, output]);
        Require(output.Count == 1 && output[0].MaterialIndex == matIndex,
            "C2: Weapon-style sections must bind the skin-overridden material, not a grey fallback.");

    }

    private static void WriteEmptyPak(string path)
    {
        // A literal UE pak v11 full-directory index with zero entries.
        using var index = new MemoryStream();
        using var writer = new BinaryWriter(index, Encoding.UTF8, leaveOpen: true);
        var mount = Encoding.UTF8.GetBytes("../../../\0");
        writer.Write(mount.Length); writer.Write(mount); writer.Write(0); writer.Write(0UL);
        writer.Write(1); writer.Write(0L); writer.Write(4L); writer.Write(SHA1.HashData(new byte[4]));
        writer.Write(1); writer.Write(0L); writer.Write(4L);
        writer.Write(SHA1.HashData(new byte[4])); writer.Write(0); writer.Write(0);
        var primary = index.ToArray();
        using var file = new BinaryWriter(File.Create(path));
        file.Write(0); file.Write(primary);
        file.Write(new byte[16]); file.Write((byte)0); file.Write(0x5A6F12E1u); file.Write(11);
        file.Write(4L); file.Write((long)primary.Length); file.Write(SHA1.HashData(primary));
        file.Write(new byte[160]);
    }

    internal static JsonObject WindingEvidence(string path)
    {
        var bytes = File.ReadAllBytes(path);
        var jsonLength = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(12, 4));
        var doc = JsonNode.Parse(bytes.AsSpan(20, jsonLength))!;
        var binStart = 20 + jsonLength + 8;
        int agreeing = 0, opposed = 0, degenerate = 0;
        float[] Read(int accessorIndex, int element, int components)
        {
            var accessor = doc["accessors"]![accessorIndex]!;
            var view = doc["bufferViews"]![accessor["bufferView"]!.GetValue<int>()]!;
            var type = accessor["componentType"]!.GetValue<int>();
            int width = type == 5123 ? 2 : 4;
            var start = binStart + (view["byteOffset"]?.GetValue<int>() ?? 0)
                + (accessor["byteOffset"]?.GetValue<int>() ?? 0)
                + element * (view["byteStride"]?.GetValue<int>() ?? components * width);
            return Enumerable.Range(0, components).Select(i => type switch
            {
                5126 => BitConverter.ToSingle(bytes, start + i * width),
                5123 => (float)BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(start + i * width, width)),
                5125 => BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(start + i * width, width)),
                _ => throw new InvalidDataException("Unsupported winding accessor.")
            }).ToArray();
        }
        foreach (var mesh in doc["meshes"]!.AsArray())
        foreach (var primitive in mesh!["primitives"]!.AsArray())
        {
            var position = primitive!["attributes"]!["POSITION"]!.GetValue<int>();
            var normal = primitive["attributes"]!["NORMAL"]!.GetValue<int>();
            var indices = primitive["indices"]!.GetValue<int>();
            var count = doc["accessors"]![indices]!["count"]!.GetValue<int>();
            for (int face = 0; face < count; face += 3)
            {
                Vector3 Vertex(int corner, int accessor)
                {
                    var index = (int)Read(indices, face + corner, 1)[0];
                    var vector = Read(accessor, index, 3);
                    return new Vector3(vector[0], vector[1], vector[2]);
                }
                var cross = Vector3.Cross(Vertex(1, position) - Vertex(0, position), Vertex(2, position) - Vertex(0, position));
                var normals = Vertex(0, normal) + Vertex(1, normal) + Vertex(2, normal);
                var dot = Vector3.Dot(cross, normals);
                var tolerance = cross.Length() * normals.Length() * 1e-6f;
                if (MathF.Abs(dot) <= tolerance) degenerate++;
                else if (dot > 0) agreeing++;
                else opposed++;
            }
        }
        return new JsonObject { ["agreeing"] = agreeing, ["opposed"] = opposed, ["degenerateOrTangent"] = degenerate };
    }

    internal static JsonObject CheckSavedMarkers(string exteriorPath, string importPath)
    {
        var bytes = File.ReadAllBytes(exteriorPath);
        var length = BinaryPrimitives.ReadInt32LittleEndian(bytes.AsSpan(12, 4));
        var glb = JsonNode.Parse(bytes.AsSpan(20, length))!;
        var saved = JsonNode.Parse(File.ReadAllText(importPath))!;
        int total = 0, weapons = 0;
        foreach (var node in glb["nodes"]!.AsArray())
        {
            var kind = node?["extras"]?["donorSocketKind"]?.GetValue<string>();
            if (kind is null) continue;
            var name = node!["name"]!.GetValue<string>();
            Require(saved["sockets"]?[name]?["kind"]?.GetValue<string>() == kind,
                $"F9: Explicit MW5 marker '{name}' did not survive the saved socket list.");
            total++;
            if (kind == "weapon") weapons++;
        }
        return new JsonObject { ["explicitExteriorMarkers"] = total, ["weaponMarkers"] = weapons,
            ["allPreserved"] = true };
    }
}

