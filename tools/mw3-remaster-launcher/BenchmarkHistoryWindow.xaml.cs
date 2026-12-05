using System.Windows;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

// Lists every saved benchmark run, newest first, so runs made in the same mode can be compared.
public partial class BenchmarkHistoryWindow : Window
{
    public BenchmarkHistoryWindow(IReadOnlyList<BenchmarkReport> reports)
    {
        InitializeComponent();
        var rows = BenchmarkDisplay.HistoryRows(reports);
        if (rows.Count == 0)
        {
            HistoryList.Visibility = Visibility.Collapsed;
            TxtEmpty.Visibility = Visibility.Visible;
        }
        else
        {
            HistoryList.ItemsSource = rows;
        }
    }
}
