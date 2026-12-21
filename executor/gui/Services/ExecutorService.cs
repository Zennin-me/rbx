using System.Diagnostics;
using System.Text;

namespace NorthstarGui.Services;

public sealed record CommandResult(int ExitCode, string StdOut, string StdErr, bool TimedOut)
{
    public string Combined => string.Join("\n", new[] { StdOut.TrimEnd(), StdErr.TrimEnd() }.Where(s => !string.IsNullOrWhiteSpace(s)));
}

public sealed class ExecutorService
{
    public string ExecutorPath { get; set; } = "";

    public bool Exists => !string.IsNullOrWhiteSpace(ExecutorPath) && File.Exists(ExecutorPath);

    public async Task<CommandResult> RunAsync(IReadOnlyList<string> args, int timeoutMs = 60000)
    {
        if (!Exists)
            return new CommandResult(-1, "", $"rbx-exec.exe not found: {ExecutorPath}", false);

        var psi = new ProcessStartInfo
        {
            FileName = ExecutorPath,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            RedirectStandardInput = true,
            CreateNoWindow = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            WorkingDirectory = Path.GetDirectoryName(ExecutorPath) ?? Environment.CurrentDirectory,
        };
        foreach (var a in args) psi.ArgumentList.Add(a);

        using var proc = new Process { StartInfo = psi };
        try
        {
            if (!proc.Start())
                return new CommandResult(-1, "", "failed to start rbx-exec.exe", false);
            proc.StandardInput.Close();
            var outTask = proc.StandardOutput.ReadToEndAsync();
            var errTask = proc.StandardError.ReadToEndAsync();
            bool timedOut = false;
            using var cts = new CancellationTokenSource(timeoutMs);
            try
            {
                await proc.WaitForExitAsync(cts.Token).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                timedOut = true;
                try { proc.Kill(entireProcessTree: true); } catch { }
            }
            string stdout = await outTask.ConfigureAwait(false);
            string stderr = await errTask.ConfigureAwait(false);
            int code = timedOut ? -1 : proc.ExitCode;
            return new CommandResult(code, stdout, stderr, timedOut);
        }
        catch (Exception ex)
        {
            return new CommandResult(-1, "", ex.Message, false);
        }
    }

    public Task<CommandResult> RunAsync(params string[] args) => RunAsync(args, 60000);
}
