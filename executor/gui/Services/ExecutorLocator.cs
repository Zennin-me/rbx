namespace bewst.me.Services;

/// <summary>Locates the installed executor binaries and UI assets relative to the GUI.</summary>
internal static class ExecutorLocator
{
    public static string ResolveExecutorDir()
    {
        foreach (string candidate in Candidates("rbx-exec.exe"))
        {
            try
            {
                if (File.Exists(candidate)) return Path.GetDirectoryName(Path.GetFullPath(candidate))!;
            }
            catch { }
        }
        return AppContext.BaseDirectory;
    }

    public static string ResolveCliPath() => Path.Combine(ResolveExecutorDir(), "rbx-exec.exe");

    public static string? ResolveWebDir()
    {
        var candidates = new List<string>();
        void AddAncestors(string start)
        {
            try
            {
                var dir = new DirectoryInfo(start);
                for (int i = 0; i < 7 && dir != null; i++, dir = dir.Parent)
                {
                    candidates.Add(Path.Combine(dir.FullName, "web"));
                    candidates.Add(Path.Combine(dir.FullName, "gui", "web"));
                    candidates.Add(Path.Combine(dir.FullName, "executor", "gui", "web"));
                }
            }
            catch { }
        }
        AddAncestors(AppContext.BaseDirectory);
        AddAncestors(Environment.CurrentDirectory);
        foreach (string candidate in candidates)
        {
            try
            {
                if (File.Exists(Path.Combine(candidate, "index.html"))) return Path.GetFullPath(candidate);
            }
            catch { }
        }
        return null;
    }

    private static List<string> Candidates(string fileName)
    {
        var candidates = new List<string>();
        void AddAncestors(string start)
        {
            try
            {
                var dir = new DirectoryInfo(start);
                for (int i = 0; i < 7 && dir != null; i++, dir = dir.Parent)
                {
                    candidates.Add(Path.Combine(dir.FullName, fileName));
                    candidates.Add(Path.Combine(dir.FullName, "bin", fileName));
                    candidates.Add(Path.Combine(dir.FullName, "executor", "bin", fileName));
                }
            }
            catch { }
        }
        AddAncestors(AppContext.BaseDirectory);
        AddAncestors(Environment.CurrentDirectory);
        return candidates;
    }
}
