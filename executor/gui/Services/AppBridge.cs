using System.Diagnostics;
using System.Net.Http;
using System.Reflection;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace bewst.me.Services;

public sealed class BridgeConfig
{
    public string Background { get; set; } = "";
    public int Dim { get; set; } = 30;
    public int Blur { get; set; } = 12;
    public string Accent { get; set; } = "champagne";
    public bool DevMode { get; set; } = false;
}

/// <summary>Backs the WebView2 UI: files, executor CLI actions, violation checks and appearance settings.</summary>
public sealed class AppBridge
{
    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        PropertyNameCaseInsensitive = true,
        WriteIndented = true,
    };

    private const int MaxRemoteScriptBytes = 4 * 1024 * 1024;
    private static readonly HttpClient Http = CreateHttpClient();

    private static HttpClient CreateHttpClient()
    {
        var client = new HttpClient { Timeout = TimeSpan.FromSeconds(40) };
        client.DefaultRequestHeaders.UserAgent.ParseAdd("bewst.me/2.0");
        return client;
    }

    private static readonly string[] ScriptExtensions = { ".lua", ".luau", ".txt" };
    private static readonly string[] BackgroundExtensions = { ".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".avif" };
    private static readonly HashSet<string> Accents = new(StringComparer.OrdinalIgnoreCase)
    {
        "champagne", "ice", "lavender", "lime", "rose", "mono",
    };

    private readonly ExecutorService _exec;
    private readonly Form _owner;
    private uint _connectedPid;
    private BridgeConfig _config = new();

    public string DataDir { get; }
    public string WorkspaceDir { get; }
    public string AutoExecDir { get; }
    public string ScriptsDir { get; }
    public string LogsDir { get; }
    public string AssetsDir { get; }
    public string ConfigPath { get; }
    public string QueueFilePath { get; }

    public AppBridge(Form owner, string cliPath)
    {
        _owner = owner;
        _exec = new ExecutorService { ExecutorPath = cliPath };
        DataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "bewst.me");
        WorkspaceDir = Path.Combine(DataDir, "workspace");
        AutoExecDir = Path.Combine(DataDir, "autoexec");
        ScriptsDir = Path.Combine(DataDir, "scripts");
        LogsDir = Path.Combine(DataDir, "logs");
        AssetsDir = Path.Combine(DataDir, "assets");
        ConfigPath = Path.Combine(DataDir, "config.json");
        QueueFilePath = Path.Combine(DataDir, "teleport_queue.txt");
        foreach (string dir in new[]
                 {
                     DataDir, WorkspaceDir, AutoExecDir, ScriptsDir, LogsDir, AssetsDir,
                     Path.Combine(DataDir, "profiles"), Path.Combine(DataDir, "dumps"),
                 })
        {
            try { Directory.CreateDirectory(dir); } catch { }
        }
        LoadConfig();
    }

    // ---------------------------------------------------------------- dispatch

    public async Task<object?> HandleAsync(string cmd, JsonElement args)
    {
        switch (cmd)
        {
            case "init": return InitPayload();
            case "status": return await StatusAsync();
            case "attach": return await AttachCommandAsync();
            case "run": return await RunScriptCoreAsync(Str(args, "source"), Str(args, "mode", "exec"));
            case "scriptbloxScripts": return await ScriptBloxScriptsAsync(args);
            case "scriptbloxTrending": return await ScriptBloxTrendingAsync();
            case "scriptbloxDetail": return await ScriptBloxDetailAsync(Str(args, "id"));
            case "fetchScriptUrl": return await FetchScriptUrlAsync(Str(args, "url"));
            case "launchPlace": return await LaunchPlaceAsync(Str(args, "placeId"), Str(args, "label", "Roblox"));
            case "listFiles": return ListFiles();
            case "readFile": return ReadFile(Str(args, "folder"), Str(args, "name"));
            case "writeFile": return WriteFile(Str(args, "folder"), Str(args, "name"), Str(args, "content"));
            case "createFile": return CreateFile(Str(args, "folder"));
            case "pickOpen": return PickOpen();
            case "pickSave": return PickSave(Str(args, "defaultName", "script.lua"), Str(args, "content"));
            case "saveAbsolute": return SaveAbsolute(Str(args, "path"), Str(args, "content"));
            case "getQueue": return GetQueue();
            case "queueScript": return await QueueScriptAsync(Str(args, "source"));
            case "clearQueue": return ClearQueue();
            case "violations": return await ViolationsAsync(Str(args, "kind", "check"));
            case "getLogs": return GetLogs();
            case "pickBackground": return PickBackground();
            case "clearBackground": return ClearBackground();
            case "getConfig": return ConfigPayload();
            case "setAppearance": return SetAppearance(args);
            case "getVersions": return GetVersions();
            case "launchVersion": return await LaunchVersionAsync(Str(args, "name"), Bool(args, "supported"));
            case "openFolder": return OpenFolder(Str(args, "which"), Str(args, "version"));
            default: throw new InvalidOperationException("Unknown command: " + cmd);
        }
    }

    // ---------------------------------------------------------------- helpers

    private static string Str(JsonElement args, string name, string def = "")
    {
        if (args.ValueKind != JsonValueKind.Object) return def;
        return args.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? def : def;
    }

    private static int Int(JsonElement args, string name, int def)
    {
        if (args.ValueKind != JsonValueKind.Object) return def;
        if (!args.TryGetProperty(name, out var v)) return def;
        if (v.ValueKind == JsonValueKind.Number && v.TryGetInt32(out int i)) return i;
        if (v.ValueKind == JsonValueKind.String && int.TryParse(v.GetString(), out i)) return i;
        return def;
    }

    private static bool Bool(JsonElement args, string name, bool def = false)
    {
        if (args.ValueKind != JsonValueKind.Object) return def;
        if (!args.TryGetProperty(name, out var v)) return def;
        return v.ValueKind == JsonValueKind.True || (v.ValueKind == JsonValueKind.String && bool.TryParse(v.GetString(), out bool b) && b);
    }

    private static string FormatOutput(CommandResult res)
    {
        var parts = new List<string>();
        if (!string.IsNullOrWhiteSpace(res.StdOut)) parts.Add(res.StdOut.TrimEnd());
        if (!string.IsNullOrWhiteSpace(res.StdErr)) parts.Add(res.StdErr.TrimEnd());
        if (res.TimedOut) parts.Add("[!] Command timed out.");
        return string.Join("\n", parts);
    }

    private static string ResolveFolderPath(string folder, string workspace, string autoexec, string scripts)
    {
        return folder.ToLowerInvariant() switch
        {
            "workspace" => workspace,
            "autoexec" => autoexec,
            "scripts" => scripts,
            _ => throw new InvalidOperationException("Unknown folder: " + folder),
        };
    }

    private static string SafeFileName(string name)
    {
        name = (name ?? "").Trim();
        if (name.Length == 0 || name != Path.GetFileName(name) || name.Contains("..") ||
            name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
            throw new InvalidOperationException("Invalid file name.");
        return name;
    }

    private static IEnumerable<string> FilterScripts(string dir)
    {
        if (!Directory.Exists(dir)) return Array.Empty<string>();
        return Directory.EnumerateFiles(dir)
            .Select(Path.GetFileName)
            .Where(n => n != null && ScriptExtensions.Contains(Path.GetExtension(n).ToLowerInvariant()))
            .Select(n => n!)
            .OrderBy(n => n, StringComparer.OrdinalIgnoreCase)
            .ToList();
    }

    private string? FolderForPath(string fullPath)
    {
        try
        {
            string full = Path.GetFullPath(fullPath);
            string ws = Path.GetFullPath(WorkspaceDir).TrimEnd('\\') + "\\";
            string ae = Path.GetFullPath(AutoExecDir).TrimEnd('\\') + "\\";
            string sc = Path.GetFullPath(ScriptsDir).TrimEnd('\\') + "\\";
            if (full.StartsWith(ws, StringComparison.OrdinalIgnoreCase)) return "workspace";
            if (full.StartsWith(ae, StringComparison.OrdinalIgnoreCase)) return "autoexec";
            if (full.StartsWith(sc, StringComparison.OrdinalIgnoreCase)) return "scripts";
        }
        catch { }
        return null;
    }

    // ---------------------------------------------------------------- init / status

    private object InitPayload() => new
    {
        robloxVersion = GeneratedProfile.RobloxVersion,
        folderVersion = GeneratedProfile.FolderVersion,
        dataDir = DataDir,
        workspaceDir = WorkspaceDir,
        autoexecDir = AutoExecDir,
        scriptsDir = ScriptsDir,
        logsDir = LogsDir,
        cliPath = _exec.ExecutorPath,
        cliExists = _exec.Exists,
        config = ConfigPayload(),
    };

    private sealed record StatusInfo(bool Ready, uint Pid, bool Running, int ExitCode, string Output);

    private async Task<StatusInfo> StatusAsync()
    {
        bool running = false;
        try
        {
            var procs = Process.GetProcessesByName("RobloxPlayerBeta");
            running = procs.Length > 0;
            foreach (var p in procs) p.Dispose();
        }
        catch { }

        if (!_exec.Exists)
            return new StatusInfo(false, 0, running, -1, "rbx-exec.exe not found");

        var res = await _exec.RunAsync(new[] { "status" }, 5000);
        string output = FormatOutput(res);
        bool ready = res.ExitCode == 0 && output.Contains("\"ready\":true", StringComparison.Ordinal);
        uint pid = 0;
        int idx = output.IndexOf("\"pid\":", StringComparison.Ordinal);
        if (idx >= 0)
        {
            int i = idx + 6;
            while (i < output.Length && char.IsWhiteSpace(output[i])) i++;
            int start = i;
            while (i < output.Length && char.IsDigit(output[i])) i++;
            if (i > start) uint.TryParse(output.AsSpan(start, i - start), out pid);
        }
        _connectedPid = ready ? pid : 0;
        return new StatusInfo(ready, pid, running, res.ExitCode, output);
    }

    private async Task<object> AttachCommandAsync()
    {
        if (!_exec.Exists)
            throw new InvalidOperationException("rbx-exec.exe was not found: " + _exec.ExecutorPath);
        var st = await StatusAsync();
        if (st.Ready)
        {
            return new
            {
                already = true,
                ok = true,
                ready = true,
                pid = st.Pid,
                exitCode = 0,
                timedOut = false,
                output = "[*] Already attached.",
            };
        }
        var res = await _exec.RunAsync(new[] { "inject" }, 150000);
        var st2 = await StatusAsync();
        return new
        {
            already = false,
            ok = res.ExitCode == 0 && st2.Ready,
            ready = st2.Ready,
            pid = st2.Pid,
            exitCode = res.ExitCode,
            timedOut = res.TimedOut,
            output = FormatOutput(res),
        };
    }

    private async Task<(bool ready, uint pid, bool attachedNow, string log, int exitCode)> AttachCoreAsync()
    {
        if (!_exec.Exists)
            return (false, 0, false, "rbx-exec.exe was not found: " + _exec.ExecutorPath, -1);
        var st = await StatusAsync();
        if (st.Ready) return (true, st.Pid, false, "", 0);
        var res = await _exec.RunAsync(new[] { "inject" }, 150000);
        var st2 = await StatusAsync();
        return (st2.Ready, st2.Pid, true, FormatOutput(res), res.ExitCode);
    }

    private async Task<object> RunScriptCoreAsync(string source, string mode)
    {
        if (string.IsNullOrWhiteSpace(source))
            throw new InvalidOperationException("Script is empty.");
        if (mode != "eval") mode = "exec";

        var attach = await AttachCoreAsync();
        if (!attach.ready)
        {
            return new
            {
                ok = false,
                exitCode = attach.exitCode,
                timedOut = false,
                attachLog = attach.log,
                command = "",
                stdout = "",
                stderr = "",
                error = attach.attachedNow ? "Attach failed." : "rbx-exec.exe was not found.",
            };
        }

        string tempPath = Path.Combine(Path.GetTempPath(), "bewst-gui-script.lua");
        File.WriteAllText(tempPath, source, new UTF8Encoding(false));
        var args = new List<string> { mode, tempPath };
        if (attach.pid != 0)
        {
            args.Add("--pid");
            args.Add(attach.pid.ToString());
        }
        var res = await _exec.RunAsync(args, 120000);
        return new
        {
            ok = res.ExitCode == 0,
            exitCode = res.ExitCode,
            timedOut = res.TimedOut,
            attachLog = attach.log,
            command = $"> rbx-exec {string.Join(" ", args)}",
            stdout = res.StdOut.TrimEnd(),
            stderr = res.StdErr.TrimEnd(),
            error = res.ExitCode != 0 ? $"rbx-exec exited with code {res.ExitCode}." : "",
        };
    }

    // ---------------------------------------------------------------- hub (ScriptBlox)

    private const string ScriptBloxBaseUrl = "https://scriptblox.com";
    private const int ScriptBloxMaxScriptBytes = 8 * 1024 * 1024;
    private static readonly HashSet<string> ScriptBloxSortFields = new(StringComparer.OrdinalIgnoreCase)
    {
        "views", "likeCount", "createdAt", "updatedAt", "dislikeCount", "accuracy",
    };

    private static string SbStr(JsonElement el, string name)
    {
        if (el.ValueKind != JsonValueKind.Object || !el.TryGetProperty(name, out var v)) return "";
        return v.ValueKind switch
        {
            JsonValueKind.String => v.GetString() ?? "",
            JsonValueKind.Number => v.GetRawText(),
            JsonValueKind.True => "true",
            JsonValueKind.False => "false",
            _ => "",
        };
    }

    private static long SbLong(JsonElement el, string name)
    {
        if (el.ValueKind != JsonValueKind.Object || !el.TryGetProperty(name, out var v)) return 0;
        if (v.ValueKind == JsonValueKind.Number)
        {
            if (v.TryGetInt64(out long l)) return l;
            if (v.TryGetDouble(out double d) && !double.IsNaN(d) && !double.IsInfinity(d)) return (long)Math.Round(d);
            return 0;
        }
        if (v.ValueKind == JsonValueKind.String && long.TryParse(v.GetString(), out long parsed)) return parsed;
        return 0;
    }

    private static bool SbBool(JsonElement el, string name)
    {
        if (el.ValueKind != JsonValueKind.Object || !el.TryGetProperty(name, out var v)) return false;
        if (v.ValueKind == JsonValueKind.True) return true;
        if (v.ValueKind == JsonValueKind.String) return v.GetString()?.Equals("true", StringComparison.OrdinalIgnoreCase) == true;
        return false;
    }

    private static string SbAbsoluteUrl(string raw)
    {
        string value = (raw ?? "").Trim();
        if (value.Length == 0) return "";
        if (value.StartsWith("http://", StringComparison.OrdinalIgnoreCase) ||
            value.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) return value;
        return ScriptBloxBaseUrl + (value.StartsWith('/') ? value : "/" + value);
    }

    private static Dictionary<string, object?> NormalizeScriptBloxScript(JsonElement script, bool includeDetail)
    {
        JsonElement game = default;
        JsonElement owner = default;
        bool hasGame = script.TryGetProperty("game", out game) && game.ValueKind == JsonValueKind.Object;
        bool hasOwner = script.TryGetProperty("owner", out owner) && owner.ValueKind == JsonValueKind.Object;
        string slug = SbStr(script, "slug");
        string updated = SbStr(script, "lastUpdate");
        if (updated.Length == 0) updated = SbStr(script, "updatedAt");
        if (updated.Length == 0) updated = SbStr(script, "contentUpdatedAt");
        if (updated.Length == 0) updated = SbStr(script, "createdAt");

        var item = new Dictionary<string, object?>
        {
            ["id"] = SbStr(script, "_id"),
            ["slug"] = slug,
            ["title"] = SbStr(script, "title"),
            ["gameId"] = hasGame ? SbLong(game, "gameId") : 0,
            ["gameName"] = hasGame ? SbStr(game, "name") : "",
            ["gameImage"] = hasGame ? SbAbsoluteUrl(SbStr(game, "imageUrl")) : "",
            ["verified"] = SbBool(script, "verified"),
            ["key"] = SbBool(script, "key"),
            ["keyless"] = SbBool(script, "keyless"),
            ["views"] = SbLong(script, "views"),
            ["executes"] = SbLong(script, "executes"),
            ["likes"] = SbLong(script, "likeCount"),
            ["dislikes"] = SbLong(script, "dislikeCount"),
            ["scriptType"] = SbStr(script, "scriptType"),
            ["isUniversal"] = SbBool(script, "isUniversal"),
            ["isPatched"] = SbBool(script, "isPatched"),
            ["image"] = SbAbsoluteUrl(SbStr(script, "image")),
            ["createdAt"] = SbStr(script, "createdAt"),
            ["updatedAt"] = updated,
            ["owner"] = hasOwner ? SbStr(owner, "username") : SbStr(script, "owner"),
            ["ownerVerified"] = hasOwner && SbBool(owner, "verified"),
            ["rawUrl"] = slug.Length > 0 ? $"{ScriptBloxBaseUrl}/raw/{Uri.EscapeDataString(slug)}" : "",
        };

        string features = SbStr(script, "features");
        if (features.Length > 0) item["features"] = features;

        if (includeDetail)
        {
            var tags = new List<string>();
            if (script.TryGetProperty("tags", out var tagsEl) && tagsEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var tag in tagsEl.EnumerateArray())
                {
                    if (tag.ValueKind != JsonValueKind.String) continue;
                    string value = (tag.GetString() ?? "").Trim();
                    if (value.Length > 0 && !tags.Contains(value)) tags.Add(value);
                }
            }
            var credits = new List<string>();
            if (script.TryGetProperty("credits", out var creditsEl) && creditsEl.ValueKind == JsonValueKind.Array)
            {
                foreach (var credit in creditsEl.EnumerateArray())
                {
                    if (credit.ValueKind != JsonValueKind.String) continue;
                    string value = (credit.GetString() ?? "").Trim();
                    if (value.Length > 0 && !credits.Contains(value)) credits.Add(value);
                }
            }
            item["tags"] = tags;
            item["credits"] = credits;
            item["script"] = SbStr(script, "script");
            item["keyLink"] = SbStr(script, "keyLink");
            item["visibility"] = SbStr(script, "visibility");
        }
        return item;
    }

    private static bool TryReadScriptBloxMessage(string body, out string message)
    {
        message = "";
        try
        {
            using var doc = JsonDocument.Parse(body);
            if (doc.RootElement.ValueKind == JsonValueKind.Object &&
                doc.RootElement.TryGetProperty("message", out var msgEl) &&
                msgEl.ValueKind == JsonValueKind.String)
            {
                message = msgEl.GetString() ?? "";
                return true;
            }
        }
        catch { /* not JSON */ }
        return false;
    }

    private static async Task<JsonElement> ScriptBloxJsonAsync(string relativePath, int timeoutSeconds = 35)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, ScriptBloxBaseUrl + relativePath);
            req.Headers.Accept.ParseAdd("application/json");
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(timeoutSeconds));
            using var resp = await Http.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, cts.Token);
            string body = await resp.Content.ReadAsStringAsync(cts.Token);
            if (!resp.IsSuccessStatusCode)
            {
                string detail = TryReadScriptBloxMessage(body, out string apiMessage) && !string.IsNullOrWhiteSpace(apiMessage)
                    ? apiMessage
                    : $"HTTP {(int)resp.StatusCode} {resp.ReasonPhrase}";
                throw new InvalidOperationException("ScriptBlox request failed: " + detail);
            }
            if (body.Length > ScriptBloxMaxScriptBytes)
                throw new InvalidOperationException("ScriptBlox response is too large.");

            JsonElement root;
            try
            {
                using var doc = JsonDocument.Parse(body);
                root = doc.RootElement.Clone();
            }
            catch (JsonException)
            {
                throw new InvalidOperationException("ScriptBlox returned an invalid JSON response.");
            }
            if (root.ValueKind == JsonValueKind.Object &&
                root.TryGetProperty("message", out var topMessage) &&
                topMessage.ValueKind == JsonValueKind.String &&
                !root.TryGetProperty("result", out _) &&
                !root.TryGetProperty("script", out _))
            {
                throw new InvalidOperationException(topMessage.GetString() ?? "ScriptBlox request failed.");
            }
            return root;
        }
        catch (TaskCanceledException)
        {
            throw new InvalidOperationException("ScriptBlox request timed out.");
        }
        catch (HttpRequestException ex)
        {
            throw new InvalidOperationException("Could not reach ScriptBlox: " + ex.Message);
        }
    }

    private static async Task<string> ScriptBloxTextAsync(string relativePath, int timeoutSeconds = 35)
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, ScriptBloxBaseUrl + relativePath);
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(timeoutSeconds));
            using var resp = await Http.SendAsync(req, HttpCompletionOption.ResponseHeadersRead, cts.Token);
            if (!resp.IsSuccessStatusCode)
                throw new InvalidOperationException($"ScriptBlox raw source request failed: HTTP {(int)resp.StatusCode} {resp.ReasonPhrase}");
            string body = await resp.Content.ReadAsStringAsync(cts.Token);
            if (body.Length > ScriptBloxMaxScriptBytes)
                throw new InvalidOperationException("ScriptBlox script source is too large.");
            return body;
        }
        catch (TaskCanceledException)
        {
            throw new InvalidOperationException("ScriptBlox raw source request timed out.");
        }
        catch (HttpRequestException ex)
        {
            throw new InvalidOperationException("Could not reach ScriptBlox: " + ex.Message);
        }
    }

    private async Task<object> ScriptBloxScriptsAsync(JsonElement args)
    {
        string query = Str(args, "query").Trim();
        if (query.Length > 120) query = query[..120];
        int page = Math.Clamp(Int(args, "page", 1), 1, 10000);
        int max = Math.Clamp(Int(args, "max", 12), 1, 20);
        string sortBy = Str(args, "sortBy", "views");
        if (!ScriptBloxSortFields.Contains(sortBy)) sortBy = "views";
        string order = Str(args, "order", "desc").Equals("asc", StringComparison.OrdinalIgnoreCase) ? "asc" : "desc";
        bool search = query.Length > 0;

        var parameters = new List<string>
        {
            "page=" + page,
            "max=" + max,
            "sortBy=" + Uri.EscapeDataString(sortBy),
            "order=" + order,
        };
        if (search) parameters.Insert(0, "q=" + Uri.EscapeDataString(query));
        if (Bool(args, "verified")) parameters.Add("verified=1");
        if (Bool(args, "keyless")) parameters.Add("key=0");
        if (Bool(args, "unpatched")) parameters.Add("patched=0");
        if (Bool(args, "universal")) parameters.Add("universal=1");
        string mode = Str(args, "mode").Trim().ToLowerInvariant();
        if (mode is "free" or "paid") parameters.Add("mode=" + mode);
        string placeId = Str(args, "placeId").Trim();
        if (placeId.Length > 0 && ulong.TryParse(placeId, out _)) parameters.Add("placeId=" + placeId);

        string endpoint = search ? "/api/script/search" : "/api/script/fetch";
        JsonElement root = await ScriptBloxJsonAsync(endpoint + "?" + string.Join("&", parameters));
        if (!root.TryGetProperty("result", out var result) || result.ValueKind != JsonValueKind.Object ||
            !result.TryGetProperty("scripts", out var scriptsEl) || scriptsEl.ValueKind != JsonValueKind.Array)
            throw new InvalidOperationException("ScriptBlox response did not include a scripts list.");

        var scripts = new List<Dictionary<string, object?>>();
        foreach (var script in scriptsEl.EnumerateArray())
        {
            if (script.ValueKind == JsonValueKind.Object)
                scripts.Add(NormalizeScriptBloxScript(script, false));
        }

        int totalPages = 1;
        if (result.TryGetProperty("totalPages", out var totalEl) && totalEl.ValueKind == JsonValueKind.Number &&
            totalEl.TryGetInt32(out int total) && total >= 1)
            totalPages = total;
        int nextPage = 0;
        if (result.TryGetProperty("nextPage", out var nextEl) && nextEl.ValueKind == JsonValueKind.Number &&
            nextEl.TryGetInt32(out int next))
            nextPage = next;
        bool hasMore = totalPages > page || nextPage > page;

        return new
        {
            query,
            endpoint = search ? "search" : "fetch",
            page,
            max,
            totalPages,
            nextPage,
            hasMore,
            count = scripts.Count,
            scripts,
            fetchedAt = DateTimeOffset.UtcNow.ToString("o"),
        };
    }

    private async Task<object> ScriptBloxTrendingAsync()
    {
        JsonElement root = await ScriptBloxJsonAsync("/api/script/trending");
        if (!root.TryGetProperty("result", out var result) || result.ValueKind != JsonValueKind.Object ||
            !result.TryGetProperty("scripts", out var scriptsEl) || scriptsEl.ValueKind != JsonValueKind.Array)
            throw new InvalidOperationException("ScriptBlox trending response did not include a scripts list.");

        var scripts = new List<Dictionary<string, object?>>();
        foreach (var script in scriptsEl.EnumerateArray())
        {
            if (script.ValueKind == JsonValueKind.Object)
                scripts.Add(NormalizeScriptBloxScript(script, false));
        }
        return new
        {
            count = scripts.Count,
            scripts,
            fetchedAt = DateTimeOffset.UtcNow.ToString("o"),
        };
    }

    private async Task<object> ScriptBloxDetailAsync(string rawId)
    {
        string identifier = (rawId ?? "").Trim();
        if (identifier.Length == 0)
            throw new InvalidOperationException("Missing ScriptBlox script id.");
        if (identifier.Length > 160) identifier = identifier[..160];

        string escaped = Uri.EscapeDataString(identifier);
        JsonElement root = await ScriptBloxJsonAsync("/api/script/" + escaped);
        if (!root.TryGetProperty("script", out var scriptEl) || scriptEl.ValueKind != JsonValueKind.Object)
            throw new InvalidOperationException("ScriptBlox returned no script data.");

        var detail = NormalizeScriptBloxScript(scriptEl, true);
        if (detail.TryGetValue("script", out var sourceObj) && string.IsNullOrWhiteSpace(sourceObj as string))
        {
            try
            {
                string raw = await ScriptBloxTextAsync("/api/script/raw/" + escaped);
                if (!string.IsNullOrWhiteSpace(raw)) detail["script"] = raw;
            }
            catch { /* keep empty source; UI reports it */ }
        }
        return detail;
    }

    private static string NormalizeScriptUrl(string rawUrl)
    {
        string trimmed = (rawUrl ?? "").Trim();
        if (!Uri.TryCreate(trimmed, UriKind.Absolute, out var uri) ||
            (uri.Scheme != Uri.UriSchemeHttp && uri.Scheme != Uri.UriSchemeHttps))
            throw new InvalidOperationException("Enter a full http(s) URL to a raw Lua/Luau script.");

        if (uri.Host.Equals("github.com", StringComparison.OrdinalIgnoreCase))
        {
            var parts = uri.AbsolutePath.Split('/', StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length >= 5 && parts[2].Equals("blob", StringComparison.OrdinalIgnoreCase))
            {
                string rest = string.Join('/', parts.Skip(4));
                uri = new Uri($"https://raw.githubusercontent.com/{parts[0]}/{parts[1]}/{parts[3]}/{rest}");
            }
        }
        return uri.AbsoluteUri;
    }

    private static string SafeDownloadName(string rawName)
    {
        string name = Path.GetFileName(Uri.UnescapeDataString(rawName ?? ""));
        if (string.IsNullOrWhiteSpace(name)) name = "script.luau";
        var invalid = Path.GetInvalidFileNameChars();
        name = new string(name.Where(c => !invalid.Contains(c)).ToArray()).Trim();
        if (name.Length == 0) name = "script.luau";
        if (name.Length > 80) name = name[..80];
        if (Path.GetExtension(name).Length == 0) name += ".luau";
        return name;
    }

    private async Task<object> FetchScriptUrlAsync(string rawUrl)
    {
        string url = NormalizeScriptUrl(rawUrl);
        using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(25));
        using var response = await Http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead, cts.Token);
        if (!response.IsSuccessStatusCode)
            throw new InvalidOperationException($"Download failed: HTTP {(int)response.StatusCode} {response.ReasonPhrase}");

        long? declared = response.Content.Headers.ContentLength;
        if (declared.HasValue && declared.Value > MaxRemoteScriptBytes)
            throw new InvalidOperationException("Script is too large (limit 4 MB).");

        await using var stream = await response.Content.ReadAsStreamAsync(cts.Token);
        using var memory = new MemoryStream();
        byte[] buffer = new byte[81920];
        int read;
        while ((read = await stream.ReadAsync(buffer, 0, buffer.Length, cts.Token)) > 0)
        {
            if (memory.Length + read > MaxRemoteScriptBytes)
                throw new InvalidOperationException("Script is too large (limit 4 MB).");
            memory.Write(buffer, 0, read);
        }

        byte[] bytes = memory.ToArray();
        string source;
        try
        {
            source = new UTF8Encoding(false, true).GetString(bytes);
        }
        catch (DecoderFallbackException)
        {
            throw new InvalidOperationException("URL did not return a UTF-8 text script.");
        }
        if (source.Length > 0 && source[0] == '\uFEFF') source = source[1..];
        if (source.IndexOf('\0') >= 0)
            throw new InvalidOperationException("URL returned binary content, not a Lua/Luau script.");

        string trimmed = source.TrimStart();
        if (trimmed.StartsWith("<", StringComparison.Ordinal) ||
            trimmed.StartsWith("<!doctype", StringComparison.OrdinalIgnoreCase) ||
            trimmed.StartsWith("<html", StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("URL returned HTML, not a raw Lua script. Use a raw script URL (for example raw.githubusercontent.com/...).");
        if (trimmed.Length == 0)
            throw new InvalidOperationException("The downloaded script is empty.");

        var uri = new Uri(url);
        string fileName = SafeDownloadName(uri.Segments.Length > 0 ? uri.Segments[^1] : "script.luau");
        string title = Path.GetFileNameWithoutExtension(fileName);
        if (string.IsNullOrWhiteSpace(title)) title = "Remote Script";
        int lines = 1;
        foreach (char c in source) if (c == '\n') lines++;
        return new
        {
            url,
            originalUrl = rawUrl.Trim(),
            fileName,
            title,
            source,
            bytes = bytes.Length,
            lines,
        };
    }

    private async Task<object> LaunchPlaceAsync(string placeId, string label)
    {
        if (!_exec.Exists)
            throw new InvalidOperationException("rbx-exec.exe was not found: " + _exec.ExecutorPath);
        string normalized = (placeId ?? "").Trim();
        bool home = normalized.Length == 0 || normalized == "0" || normalized.Equals("home", StringComparison.OrdinalIgnoreCase);
        if (!home && !ulong.TryParse(normalized, out _))
            throw new InvalidOperationException("Invalid Place ID.");
        var args = home ? new[] { "inject" } : new[] { "inject", "--place", normalized };
        var res = await _exec.RunAsync(args, 150000);
        var st = await StatusAsync();
        return new
        {
            label,
            placeId = home ? "" : normalized,
            ok = res.ExitCode == 0,
            ready = st.Ready,
            pid = st.Pid,
            exitCode = res.ExitCode,
            timedOut = res.TimedOut,
            command = home ? "> rbx-exec inject (home)" : $"> rbx-exec inject --place {normalized}",
            output = FormatOutput(res),
        };
    }

    // ---------------------------------------------------------------- files

    private object ListFiles() => new
    {
        workspace = FilterScripts(WorkspaceDir).ToArray(),
        autoexec = FilterScripts(AutoExecDir).ToArray(),
        scripts = FilterScripts(ScriptsDir).ToArray(),
        workspaceDir = WorkspaceDir,
        autoexecDir = AutoExecDir,
        scriptsDir = ScriptsDir,
    };

    private object ReadFile(string folder, string name)
    {
        string dir = ResolveFolderPath(folder, WorkspaceDir, AutoExecDir, ScriptsDir);
        string safe = SafeFileName(name);
        string path = Path.Combine(dir, safe);
        if (!File.Exists(path)) throw new InvalidOperationException("File not found: " + safe);
        string content = File.ReadAllText(path, Encoding.UTF8);
        return new { folder, name = safe, path, content };
    }

    private object WriteFile(string folder, string name, string content)
    {
        string dir = ResolveFolderPath(folder, WorkspaceDir, AutoExecDir, ScriptsDir);
        string safe = SafeFileName(name);
        if (string.IsNullOrEmpty(Path.GetExtension(safe))) safe += ".lua";
        string path = Path.Combine(dir, safe);
        File.WriteAllText(path, content, new UTF8Encoding(false));
        return new { folder, name = safe, path };
    }

    private object CreateFile(string folder)
    {
        string dir = ResolveFolderPath(folder, WorkspaceDir, AutoExecDir, ScriptsDir);
        int n = 1;
        string name;
        do { name = $"script_{n}.lua"; n++; } while (File.Exists(Path.Combine(dir, name)));
        string path = Path.Combine(dir, name);
        string content = "-- bewst.me script\n";
        File.WriteAllText(path, content, new UTF8Encoding(false));
        return new { folder, name, path, content };
    }

    private object PickOpen()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Open Luau script",
            Filter = "Luau scripts (*.lua;*.luau)|*.lua;*.luau|Text files (*.txt)|*.txt|All files (*.*)|*.*",
            InitialDirectory = Directory.Exists(WorkspaceDir) && Directory.EnumerateFiles(WorkspaceDir).Any()
                ? WorkspaceDir
                : DataDir,
        };
        if (dlg.ShowDialog(_owner) != DialogResult.OK)
            return new { cancelled = true };
        string content = File.ReadAllText(dlg.FileName, Encoding.UTF8);
        string? folder = FolderForPath(dlg.FileName);
        return new
        {
            cancelled = false,
            path = dlg.FileName,
            name = Path.GetFileName(dlg.FileName),
            folder = folder ?? "",
            content,
        };
    }

    private object PickSave(string defaultName, string content)
    {
        using var dlg = new SaveFileDialog
        {
            Title = "Save Luau script",
            Filter = "Luau scripts (*.lua)|*.lua|All files (*.*)|*.*",
            FileName = string.IsNullOrWhiteSpace(defaultName) ? "script.lua" : defaultName,
            DefaultExt = "lua",
            AddExtension = true,
            InitialDirectory = WorkspaceDir,
        };
        if (dlg.ShowDialog(_owner) != DialogResult.OK)
            return new { cancelled = true };
        File.WriteAllText(dlg.FileName, content, new UTF8Encoding(false));
        string? folder = FolderForPath(dlg.FileName);
        return new
        {
            cancelled = false,
            path = dlg.FileName,
            name = Path.GetFileName(dlg.FileName),
            folder = folder ?? "",
        };
    }

    private object SaveAbsolute(string path, string content)
    {
        if (string.IsNullOrWhiteSpace(path)) throw new InvalidOperationException("No file path.");
        File.WriteAllText(path, content, new UTF8Encoding(false));
        string? folder = FolderForPath(path);
        return new { path, name = Path.GetFileName(path), folder = folder ?? "" };
    }

    // ---------------------------------------------------------------- TP handler / queue

    private object GetQueue()
    {
        var entries = new List<string>();
        bool exists = File.Exists(QueueFilePath);
        if (exists)
        {
            foreach (string raw in File.ReadAllLines(QueueFilePath, Encoding.UTF8))
            {
                string line = raw.Trim();
                if (line.Length == 0) continue;
                try { entries.Add(Encoding.UTF8.GetString(Convert.FromBase64String(line))); }
                catch { entries.Add("[undecodable entry] " + line); }
            }
        }
        return new { exists, path = QueueFilePath, entries };
    }

    private async Task<object> QueueScriptAsync(string source)
    {
        if (string.IsNullOrWhiteSpace(source))
            throw new InvalidOperationException("Queue script is empty.");
        string tempPath = Path.Combine(Path.GetTempPath(), "bewst-gui-queue.lua");
        File.WriteAllText(tempPath, source, new UTF8Encoding(false));
        var args = new List<string> { "queue", tempPath };
        if (_connectedPid != 0)
        {
            args.Add("--pid");
            args.Add(_connectedPid.ToString());
        }
        var res = await _exec.RunAsync(args, 120000);
        return new
        {
            ok = res.ExitCode == 0,
            exitCode = res.ExitCode,
            timedOut = res.TimedOut,
            command = $"> rbx-exec {string.Join(" ", args)}",
            stdout = res.StdOut.TrimEnd(),
            stderr = res.StdErr.TrimEnd(),
            output = FormatOutput(res),
        };
    }

    private object ClearQueue()
    {
        bool cleared = false;
        if (File.Exists(QueueFilePath))
        {
            File.Delete(QueueFilePath);
            cleared = true;
        }
        return new { cleared, path = QueueFilePath };
    }

    // ---------------------------------------------------------------- violations

    private async Task<object> ViolationsAsync(string kind)
    {
        if (!_exec.Exists)
            throw new InvalidOperationException("rbx-exec.exe was not found: " + _exec.ExecutorPath);
        bool selftest = kind == "selftest";
        var args = new List<string> { "violations" };
        if (selftest)
        {
            args.Add("selftest");
            args.Add("--simulate-violation");
            args.Add("--json");
        }
        else
        {
            args.Add("check");
            args.Add("--json");
            if (_connectedPid != 0)
            {
                args.Add("--pid");
                args.Add(_connectedPid.ToString());
            }
        }
        var res = await _exec.RunAsync(args, 30000);
        string text = res.StdOut.Trim();
        int start = text.IndexOf('{');
        int end = text.LastIndexOf('}');
        JsonElement? report = null;
        string? parseError = null;
        if (start >= 0 && end > start)
        {
            try
            {
                using var doc = JsonDocument.Parse(text.Substring(start, end - start + 1));
                report = doc.RootElement.Clone();
            }
            catch (JsonException ex) { parseError = ex.Message; }
        }
        else
        {
            parseError = "No JSON report returned.";
        }
        return new
        {
            kind = selftest ? "selftest" : "check",
            selftest,
            exitCode = res.ExitCode,
            timedOut = res.TimedOut,
            command = $"> rbx-exec {string.Join(" ", args)}",
            stdout = res.StdOut.TrimEnd(),
            stderr = res.StdErr.TrimEnd(),
            output = FormatOutput(res),
            report,
            parseError,
        };
    }

    // ---------------------------------------------------------------- logs

    private object GetLogs()
    {
        string path = Path.Combine(LogsDir, "executor.log");
        if (!File.Exists(path))
            return new { exists = false, path, text = "" };
        string text;
        using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        using (var sr = new StreamReader(fs, Encoding.UTF8))
            text = sr.ReadToEnd();
        string[] lines = text.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
        int skip = Math.Max(0, lines.Length - 600);
        return new { exists = true, path, text = string.Join("\n", lines.Skip(skip)) };
    }

    // ---------------------------------------------------------------- appearance / config

    private void LoadConfig()
    {
        try
        {
            if (File.Exists(ConfigPath))
            {
                var loaded = JsonSerializer.Deserialize<BridgeConfig>(File.ReadAllText(ConfigPath, Encoding.UTF8), JsonOpts);
                if (loaded != null) _config = loaded;
            }
        }
        catch { _config = new BridgeConfig(); }
        _config.Dim = Math.Clamp(_config.Dim, 0, 90);
        _config.Blur = Math.Clamp(_config.Blur, 0, 32);
        if (!Accents.Contains(_config.Accent ?? "")) _config.Accent = "champagne";
        _config.Background ??= "";
    }

    private void SaveConfig()
    {
        try { File.WriteAllText(ConfigPath, JsonSerializer.Serialize(_config, JsonOpts), new UTF8Encoding(false)); }
        catch { }
    }

    private object ConfigPayload()
    {
        string? url = null;
        if (!string.IsNullOrEmpty(_config.Background))
        {
            string p = Path.Combine(AssetsDir, _config.Background);
            if (File.Exists(p))
                url = $"https://bg.bewst.local/{Uri.EscapeDataString(_config.Background)}?v={File.GetLastWriteTimeUtc(p).Ticks}";
        }
        return new
        {
            background = _config.Background,
            backgroundUrl = url,
            dim = _config.Dim,
            blur = _config.Blur,
            accent = _config.Accent,
            devMode = _config.DevMode,
        };
    }

    private object SetAppearance(JsonElement args)
    {
        _config.Dim = Math.Clamp(Int(args, "dim", _config.Dim), 0, 90);
        _config.Blur = Math.Clamp(Int(args, "blur", _config.Blur), 0, 32);
        string accent = Str(args, "accent", _config.Accent);
        if (Accents.Contains(accent)) _config.Accent = accent.ToLowerInvariant();
        _config.DevMode = Bool(args, "devMode", _config.DevMode);
        SaveConfig();
        return ConfigPayload();
    }

    private void DeleteOldBackgrounds(string? except = null)
    {
        foreach (string ext in BackgroundExtensions)
        {
            string p = Path.Combine(AssetsDir, "background" + ext);
            if (except != null && string.Equals(Path.GetFullPath(p), Path.GetFullPath(except), StringComparison.OrdinalIgnoreCase)) continue;
            try { if (File.Exists(p)) File.Delete(p); } catch { }
        }
    }

    private object PickBackground()
    {
        using var dlg = new OpenFileDialog
        {
            Title = "Choose background image or GIF",
            Filter = "Images and GIFs (*.png;*.jpg;*.jpeg;*.webp;*.gif;*.bmp;*.avif)|*.png;*.jpg;*.jpeg;*.webp;*.gif;*.bmp;*.avif|All files (*.*)|*.*",
            InitialDirectory = Environment.GetFolderPath(Environment.SpecialFolder.MyPictures),
        };
        if (dlg.ShowDialog(_owner) != DialogResult.OK)
            return new { cancelled = true, config = ConfigPayload() };
        string ext = Path.GetExtension(dlg.FileName).ToLowerInvariant();
        if (!BackgroundExtensions.Contains(ext))
            throw new InvalidOperationException("Unsupported background format: " + ext);
        Directory.CreateDirectory(AssetsDir);
        string dest = Path.Combine(AssetsDir, "background" + ext);
        DeleteOldBackgrounds(dest);
        if (!string.Equals(Path.GetFullPath(dlg.FileName), Path.GetFullPath(dest), StringComparison.OrdinalIgnoreCase))
            File.Copy(dlg.FileName, dest, true);
        _config.Background = "background" + ext;
        SaveConfig();
        return new { cancelled = false, config = ConfigPayload() };
    }

    private object ClearBackground()
    {
        DeleteOldBackgrounds();
        _config.Background = "";
        SaveConfig();
        return new { cleared = true, config = ConfigPayload() };
    }

    // ---------------------------------------------------------------- versions / folders

    private object GetVersions()
    {
        string versionsRoot = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Roblox", "Versions");
        var installed = new List<object>();
        try
        {
            if (Directory.Exists(versionsRoot))
            {
                foreach (var dir in new DirectoryInfo(versionsRoot).GetDirectories("version-*")
                             .Where(d => File.Exists(Path.Combine(d.FullName, "RobloxPlayerBeta.exe")))
                             .OrderByDescending(d => d.LastWriteTimeUtc))
                {
                    installed.Add(new
                    {
                        name = dir.Name,
                        path = dir.FullName,
                        supported = string.Equals(dir.Name, GeneratedProfile.FolderVersion, StringComparison.OrdinalIgnoreCase),
                    });
                }
            }
        }
        catch { }
        return new
        {
            robloxVersion = GeneratedProfile.RobloxVersion,
            folderVersion = GeneratedProfile.FolderVersion,
            installed,
        };
    }

    private async Task<object> LaunchVersionAsync(string name, bool supported)
    {
        if (supported)
            return await LaunchPlaceAsync("", "Pinned Roblox");
        string versionsRoot = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Roblox", "Versions");
        string exe = Path.Combine(versionsRoot, SafeFileName(name), "RobloxPlayerBeta.exe");
        if (!File.Exists(exe)) throw new InvalidOperationException("Roblox build not found: " + name);
        Process.Start(new ProcessStartInfo(exe)
        {
            WorkingDirectory = Path.GetDirectoryName(exe) ?? versionsRoot,
            UseShellExecute = true,
        });
        return new { label = name, ok = true, output = "Launched " + name, exitCode = 0, timedOut = false };
    }

    private object OpenFolder(string which, string version)
    {
        string target = which.ToLowerInvariant() switch
        {
            "workspace" => WorkspaceDir,
            "autoexec" => AutoExecDir,
            "scripts" => ScriptsDir,
            "logs" => LogsDir,
            "assets" => AssetsDir,
            "profiles" => Path.Combine(DataDir, "profiles"),
            "dumps" => Path.Combine(DataDir, "dumps"),
            "version" => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Roblox", "Versions", SafeFileName(version)),
            _ => DataDir,
        };
        if (!Directory.Exists(target))
        {
            if (which is "workspace" or "autoexec" or "scripts" or "logs" or "assets" or "profiles" or "dumps") Directory.CreateDirectory(target);
            else throw new InvalidOperationException("Folder not found: " + target);
        }
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{target}\"") { UseShellExecute = true });
        return new { opened = target };
    }
}
