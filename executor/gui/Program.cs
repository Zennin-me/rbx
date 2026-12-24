using bewst.me.Services;

namespace bewst.me;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        ApplicationConfiguration.Initialize();
        Application.SetColorMode(SystemColorMode.Dark);

        // The licence gate runs before the shell exists: no WebView, no bridge,
        // no injector and no ScriptBlox request until the loader is authorised.
        // Dev loaders (BEWST_DEV) report gated == false and go straight through.
        if (!AuthFlow.EnsureAuthorized(ExecutorLocator.ResolveCliPath(), out string? error))
        {
            if (!string.IsNullOrEmpty(error))
            {
                MessageBox.Show(error, "bewst.me", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
            return;
        }

        Application.Run(new Forms.MainForm());
    }
}
