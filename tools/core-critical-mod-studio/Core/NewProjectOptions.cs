using System.IO;

namespace CoreCriticalModStudio.Core;

public enum NewProjectChoice
{
    Empty,
    ImportDonor,
    HatamotoExample
}

public sealed record NewProjectOptions(ProjectKind Kind, string Model, NewProjectChoice Choice)
{
    public MechProject Create(string folder, ModStudioLayout layout)
    {
        if (Kind != ProjectKind.Mech)
            throw new NotSupportedException("Only mech projects can be created in this Studio build.");
        if (Choice == NewProjectChoice.ImportDonor) DonorImportFeature.RequireEnabled();
        if (Choice is NewProjectChoice.Empty or NewProjectChoice.ImportDonor)
            return MechProject.CreatePending(folder, Model, layout.InstallRoot);
        if (Choice != NewProjectChoice.HatamotoExample)
            throw new ArgumentOutOfRangeException(nameof(Choice));
        // Validate the name before creating any template files.
        if (!System.Text.RegularExpressions.Regex.IsMatch(Model, @"\A[a-z][a-z0-9_]{0,14}\z")
            || Model is "soil" or "icon")
            throw new InvalidDataException("Choose a valid model name before creating the project.");
        var project = MechProject.Create(folder, layout.TemplatePath, layout.InstallRoot);
        project.SetModel(Model);
        project.Save();
        return project;
    }
}
