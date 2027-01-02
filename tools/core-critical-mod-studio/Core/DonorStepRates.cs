using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// How many steps a fitted mech takes for each step of the MW3 mech, at the same speed. A
/// smaller mech has shorter legs, so it must step faster to keep up.
/// </summary>
public sealed record DonorStepRates(double Walking, double TopSpeed)
{
    /// <summary>
    /// Reads the fitter's gait report; null unless all its movements work. Runs from before
    /// the fitter compared top speeds have no step rate either.
    /// </summary>
    internal static DonorStepRates? Read(JsonObject gaitReport)
    {
        bool accepted = gaitReport["accepted"]?.GetValue<bool>() == true;
        if (!accepted || gaitReport["step_rate"] is not JsonObject rate) return null;
        return new DonorStepRates(
            rate["walk"]!.GetValue<double>(), rate["top_speed"]!.GetValue<double>());
    }

    /// <summary>The rates at another height. Twice as tall means half as many steps.</summary>
    public DonorStepRates AtHeight(double fittedHeight, double otherHeight) =>
        new(Walking * fittedHeight / otherHeight, TopSpeed * fittedHeight / otherHeight);

    /// <param name="mech">The MW3 mech that the model moves like, such as "Bushwacker".</param>
    /// <param name="isEstimate">True when the movements were not fitted at this height.</param>
    public string Describe(string mech, bool isEstimate)
    {
        string walking = DescribeRate(Walking, isEstimate);
        string topSpeed = DescribeRate(TopSpeed, isEstimate);
        string steps = walking == topSpeed
            ? $"{walking} when walking and at top speed"
            : $"{walking} when walking, {topSpeed} at top speed";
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
