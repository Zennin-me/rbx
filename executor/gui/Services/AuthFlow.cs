using System.Text.Json;

namespace bewst.me.Services;

public sealed record AuthState(bool Gated, bool Authorized, string Tier, long Expires, bool Premium);

public sealed record BeginResult(string Status, string Nonce, string Url, bool Opened);

public sealed record PollResult(string Status, string Key);

/// <summary>
/// Thin client over `rbx-exec auth ...`, which owns the whole licence wire
/// contract. Release builds report <see cref="AuthState.Gated"/>; the dev
/// loader (BEWST_DEV) reports gated == false and never shows an unlock page.
/// </summary>
public static class AuthFlow
{
    public static AuthState? Query(string cliPath)
    {
        string? line = JsonLine(Run(cliPath, "auth", "status").StdOut);
        if (line is null) return null;
        try
        {
            using var doc = JsonDocument.Parse(line);
            var root = doc.RootElement;
            return new AuthState(
                root.TryGetProperty("gated", out var gated) && gated.GetBoolean(),
                root.TryGetProperty("authorized", out var authorized) && authorized.GetBoolean(),
                root.TryGetProperty("tier", out var tier) && tier.ValueKind == JsonValueKind.String ? tier.GetString() ?? "" : "",
                root.TryGetProperty("expires", out var expires) && expires.TryGetInt64(out long stamp) ? stamp : 0,
                root.TryGetProperty("premium", out var premium) && premium.GetBoolean());
        }
        catch (JsonException)
        {
            return null;
        }
    }

    public static BeginResult Begin(string cliPath)
    {
        using var doc = Parse(Run(cliPath, "auth", "begin").StdOut);
        if (doc is null) return new BeginResult("error", "", "", false);
        var root = doc.RootElement;
        return new BeginResult(
            Text(root, "status"),
            Text(root, "nonce"),
            Text(root, "url"),
            root.TryGetProperty("opened", out var opened) && opened.ValueKind == JsonValueKind.True);
    }

    public static PollResult Poll(string cliPath, string nonce)
    {
        using var doc = Parse(Run(cliPath, "auth", "poll", "--nonce", nonce).StdOut);
        if (doc is null) return new PollResult("pending", "");
        var root = doc.RootElement;
        return new PollResult(Text(root, "status"), Text(root, "key"));
    }

    public static string Redeem(string cliPath, string key)
    {
        using var doc = Parse(Run(cliPath, "auth", "redeem", "--key", key).StdOut);
        return doc is null ? "error" : Text(doc.RootElement, "status");
    }

    /// <summary>
    /// Blocks until the loader is authorised. Returns false when the operator
    /// cancels or the gate refuses. Dev loaders return true immediately.
    /// </summary>
    public static bool EnsureAuthorized(string cliPath, out string? error)
    {
        error = null;
        if (!File.Exists(cliPath))
        {
            error = "rbx-exec.exe was not found next to bewst.me.exe.\nReinstall the loader or rebuild the executor.";
            return false;
        }

        // A release CLI always answers `auth status` with JSON. No answer means
        // the gate state is unknown, and an unknown gate never opens the shell.
        AuthState? state = Query(cliPath);
        if (state is null)
        {
            error = "rbx-exec.exe did not report its licence state.\nReinstall the loader or rebuild the executor.";
            return false;
        }
        if (!state.Gated || state.Authorized) return true;

        using var form = new Forms.UnlockForm(cliPath);
        return form.ShowDialog() == DialogResult.OK;
    }

    private static CommandResult Run(string cliPath, params string[] args)
    {
        if (!File.Exists(cliPath)) return new CommandResult(-1, "", $"rbx-exec.exe not found: {cliPath}", false);
        var service = new ExecutorService { ExecutorPath = cliPath };
        return service.RunAsync(args, 45000).GetAwaiter().GetResult();
    }

    private static JsonDocument? Parse(string stdout)
    {
        string? line = JsonLine(stdout);
        if (line is null) return null;
        try
        {
            return JsonDocument.Parse(line);
        }
        catch (JsonException)
        {
            return null;
        }
    }

    private static string Text(JsonElement root, string name) =>
        root.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";

    private static string? JsonLine(string output)
    {
        foreach (string raw in output.Split('\n'))
        {
            string line = raw.Trim();
            if (line.StartsWith('{') && line.EndsWith('}')) return line;
        }
        return null;
    }
}
