using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// How many steps a fitted mech takes for each step of the MW3 mech, at the same speed. A
/// smaller mech has shorter legs, so it must step faster to keep up.
/// </summary>
public sealed record DonorStepRates(double Walking, double Running)
{
    /// <summary>Reads the fitter's gait report; null unless all its movements work.</summary>
    internal static DonorStepRates? Read(JsonObject gaitReport)
    {
        if (gaitReport["accepted"]?.GetValue<bool>() != true) return null;
        double? walking = ReadRate(gaitReport, "walk");
        double? running = ReadRate(gaitReport, "run");
        return walking is null || running is null
            ? null
            : new DonorStepRates(walking.Value, running.Value);
    }

    private static double? ReadRate(JsonObject gaitReport, string movement) =>
        gaitReport["movements"]?[movement]?["visual"]?["cadence_factor"]?.GetValue<double>();

    /// <summary>The rates at another height. Twice as tall means half as many steps.</summary>
    public DonorStepRates AtHeight(double fittedHeight, double otherHeight) =>
        new(Walking * fittedHeight / otherHeight, Running * fittedHeight / otherHeight);

    /// <param name="mech">The MW3 mech that the model moves like, such as "Bushwacker".</param>
    /// <param name="isEstimate">True when the movements were not fitted at this height.</param>
    public string Describe(string mech, bool isEstimate)
    {
        string walking = DescribeRate(Walking, isEstimate);
        string running = DescribeRate(Running, isEstimate);
        string steps = walking == running
            ? $"{walking} when walking and running"
            : $"{walking} when walking, {running} when running";
        return $"At the same speed as MW3's {mech}, it steps {steps}.";
    }

    private static string DescribeRate(double rate, bool isEstimate)
    {
        string number = rate.ToString(isEstimate ? "0.0" : "0.00");
        if (number == 1.0.ToString(isEstimate ? "0.0" : "0.00")) return "at the same pace";
        string amount = (isEstimate ? "about " : "") + number;
        return rate > 1 ? $"{amount} times as fast" : $"slower ({amount} times as fast)";
    }
}
