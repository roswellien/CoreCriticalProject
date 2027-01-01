using System.IO;
using System.Windows;
using System.Windows.Controls;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// How a section shows an error: the plain message in its details box, and the whole error with
/// its stack trace in a collapsed expander the user can open.
/// </summary>
internal static class ErrorDetails
{
    /// <summary>
    /// Shows an error. The exceptions whose message is written for the user get that message
    /// alone; any other exception is a surprise and says so. A new error always closes the
    /// technical details first.
    /// </summary>
    internal static void Show(
        Exception error, TextBox details, Expander technicalDetails, TextBox technicalText)
    {
        ArgumentNullException.ThrowIfNull(error);
        bool plainMessage = error is IOException or InvalidOperationException
            or InvalidDataException or UnauthorizedAccessException;
        details.Text = plainMessage
            ? error.Message
            : "Something unexpected went wrong. " + error.Message;
        technicalDetails.IsExpanded = false;
        SetTechnicalText(error.ToString(), technicalDetails, technicalText);
    }

    /// <summary>Sets the technical text; the expander is hidden while there is none.</summary>
    internal static void SetTechnicalText(
        string text, Expander technicalDetails, TextBox technicalText)
    {
        technicalText.Text = text;
        technicalDetails.Visibility = text.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
    }
}
