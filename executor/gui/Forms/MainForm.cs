using System.Diagnostics;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Windows.Forms;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;
using NorthstarGui.Services;

namespace NorthstarGui.Forms;

public sealed class MainForm : Form
{
    private const int WM_NCHITTEST = 0x84;
    private const int WM_GETMINMAXINFO = 0x24;
    private const int HTCLIENT = 1;
    private const int HTLEFT = 10, HTRIGHT = 11, HTTOP = 12, HTTOPLEFT = 13;
    private const int HTTOPRIGHT = 14, HTBOTTOM = 15, HTBOTTOMLEFT = 16, HTBOTTOMRIGHT = 17;
    private const int WM_NCLBUTTONDOWN = 0xA1;
    private const int HTCAPTION = 2;

    [StructLayout(LayoutKind.Sequential)]
    private struct POINT { public int X, Y; }

    [StructLayout(LayoutKind.Sequential)]
    private struct RECT { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MINMAXINFO
    {
        public POINT ptReserved, ptMaxSize, ptMaxPosition, ptMinTrackSize, ptMaxTrackSize;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MONITORINFO
    {
        public int cbSize;
        public RECT rcMonitor, rcWork;
        public uint dwFlags;
    }

    [DllImport("user32.dll")] private static extern bool ReleaseCapture();
    [DllImport("user32.dll")] private static extern IntPtr SendMessage(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
    [DllImport("user32.dll")] private static extern bool GetMonitorInfo(IntPtr hMonitor, ref MONITORINFO lpmi);
    [DllImport("dwmapi.dll")] private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

    private static readonly JsonSerializerOptions BridgeJson = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
    };

    private readonly WebView2 _web = new();
    private readonly AppBridge _bridge;
    private bool _webReady;
    private bool _webInitializing;

    public MainForm()
    {
        string executorDir = ResolveExecutorDir();
        _bridge = new AppBridge(this, Path.Combine(executorDir, "rbx-exec.exe"));
        InitializeWindow();
        _web.Dock = DockStyle.Fill;
        _web.Margin = Padding.Empty;
        Controls.Add(_web);
        Shown += async (_, _) => await InitializeWebAsync();
        Resize += (_, _) => OnWindowStateChanged();
        FormClosing += (_, _) =>
        {
            try { _web.Dispose(); } catch { }
        };
    }

    protected override CreateParams CreateParams
    {
        get
        {
            var cp = base.CreateParams;
            cp.Style |= 0x20000 | 0x80000;
            cp.ClassStyle |= 0x20000;
            return cp;
        }
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        try
        {
            int dark = 1;
            DwmSetWindowAttribute(Handle, 20, ref dark, 4);
            int corner = 2; // DWMWCP_ROUND
            DwmSetWindowAttribute(Handle, 33, ref corner, 4);
        }
        catch { }
    }

    protected override void WndProc(ref Message m)
    {
        if (m.Msg == WM_NCHITTEST)
        {
            base.WndProc(ref m);
            if ((int)m.Result == HTCLIENT && WindowState != FormWindowState.Maximized)
            {
                Point p = PointToClient(Cursor.Position);
                int b = Math.Max(5, (int)(6 * DeviceDpi / 96.0));
                bool left = p.X < b;
                bool right = p.X >= ClientSize.Width - b;
                bool top = p.Y < b;
                bool bottom = p.Y >= ClientSize.Height - b;
                if (top && left) m.Result = (IntPtr)HTTOPLEFT;
                else if (top && right) m.Result = (IntPtr)HTTOPRIGHT;
                else if (bottom && left) m.Result = (IntPtr)HTBOTTOMLEFT;
                else if (bottom && right) m.Result = (IntPtr)HTBOTTOMRIGHT;
                else if (left) m.Result = (IntPtr)HTLEFT;
                else if (right) m.Result = (IntPtr)HTRIGHT;
                else if (top) m.Result = (IntPtr)HTTOP;
                else if (bottom) m.Result = (IntPtr)HTBOTTOM;
            }
            return;
        }
        if (m.Msg == WM_GETMINMAXINFO)
        {
            var mmi = Marshal.PtrToStructure<MINMAXINFO>(m.LParam);
            IntPtr monitor = MonitorFromWindow(Handle, 2);
            var mi = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
            if (monitor != IntPtr.Zero && GetMonitorInfo(monitor, ref mi))
            {
                mmi.ptMaxPosition.X = mi.rcWork.Left - mi.rcMonitor.Left;
                mmi.ptMaxPosition.Y = mi.rcWork.Top - mi.rcMonitor.Top;
                mmi.ptMaxSize.X = mi.rcWork.Right - mi.rcWork.Left;
                mmi.ptMaxSize.Y = mi.rcWork.Bottom - mi.rcWork.Top;
                Marshal.StructureToPtr(mmi, m.LParam, true);
            }
        }
        base.WndProc(ref m);
    }

    private void InitializeWindow()
    {
        Text = "bewst.me";
        FormBorderStyle = FormBorderStyle.None;
        StartPosition = FormStartPosition.CenterScreen;
        Size = new Size(920, 610);
        MinimumSize = new Size(780, 540);
        BackColor = Color.FromArgb(40, 40, 50);
        Padding = new Padding(1);
        Font = new Font("Segoe UI", 9.5f);
        AutoScaleMode = AutoScaleMode.Dpi;
        DoubleBuffered = true;
        SetStyle(ControlStyles.ResizeRedraw, true);
    }

    private static string ResolveExecutorDir()
    {
        var candidates = new List<string>();
        void AddAncestors(string start)
        {
            try
            {
                var dir = new DirectoryInfo(start);
                for (int i = 0; i < 7 && dir != null; i++, dir = dir.Parent)
                {
                    candidates.Add(Path.Combine(dir.FullName, "rbx-exec.exe"));
                    candidates.Add(Path.Combine(dir.FullName, "bin", "rbx-exec.exe"));
                    candidates.Add(Path.Combine(dir.FullName, "executor", "bin", "rbx-exec.exe"));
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
                if (File.Exists(candidate)) return Path.GetDirectoryName(Path.GetFullPath(candidate))!;
            }
            catch { }
        }
        return AppContext.BaseDirectory;
    }

    private static string? ResolveWebDir()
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

    private async Task InitializeWebAsync()
    {
        if (_webInitializing || _webReady) return;
        _webInitializing = true;
        try
        {
            string webDir = ResolveWebDir()
                ?? throw new DirectoryNotFoundException("UI assets folder (web/index.html) was not found. Re-run bootstrap.ps1 or rebuild the GUI.");
            string userData = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "bewst.me", "webview");
            Directory.CreateDirectory(userData);
            Directory.CreateDirectory(_bridge.AssetsDir);
            var env = await CoreWebView2Environment.CreateAsync(null, userData);
            await _web.EnsureCoreWebView2Async(env);
            CoreWebView2 core = _web.CoreWebView2;
            _web.DefaultBackgroundColor = Color.FromArgb(8, 9, 13);
            core.Settings.AreDefaultContextMenusEnabled = false;
            core.Settings.AreDevToolsEnabled = true;
            core.Settings.IsStatusBarEnabled = false;
            core.Settings.IsZoomControlEnabled = false;
            core.Settings.AreBrowserAcceleratorKeysEnabled = false;
            core.Settings.IsSwipeNavigationEnabled = false;
            core.Settings.IsPasswordAutosaveEnabled = false;
            core.Settings.IsGeneralAutofillEnabled = false;
            core.SetVirtualHostNameToFolderMapping("bewst.local", webDir, CoreWebView2HostResourceAccessKind.Allow);
            core.SetVirtualHostNameToFolderMapping("bg.bewst.local", _bridge.AssetsDir, CoreWebView2HostResourceAccessKind.Allow);
            core.WebMessageReceived += OnWebMessageReceived;
            core.NavigationCompleted += OnNavigationCompleted;
            core.DocumentTitleChanged += (_, _) =>
            {
                try
                {
                    if (!string.IsNullOrWhiteSpace(core.DocumentTitle)) Text = core.DocumentTitle;
                }
                catch { }
            };
            _webReady = true;
            core.Navigate($"https://bewst.local/index.html?v={DateTimeOffset.UtcNow.ToUnixTimeMilliseconds()}");
        }
        catch (Exception ex)
        {
            _webInitializing = false;
            MessageBox.Show(this, "Could not start the bewst.me interface:\n\n" + ex.Message, "bewst.me", MessageBoxButtons.OK, MessageBoxIcon.Error);
            Close();
        }
    }

    private async void OnNavigationCompleted(object? sender, CoreWebView2NavigationCompletedEventArgs e)
    {
        if (!e.IsSuccess) return;
        string? jsPath = Environment.GetEnvironmentVariable("BEWST_AUTOMATION_JS");
        if (string.IsNullOrWhiteSpace(jsPath) || !File.Exists(jsPath)) return;
        try
        {
            string js = File.ReadAllText(jsPath);
            await _web.CoreWebView2.ExecuteScriptAsync(js);
        }
        catch { }
    }

    private async void OnWebMessageReceived(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        JsonDocument doc;
        try
        {
            doc = JsonDocument.Parse(e.WebMessageAsJson);
        }
        catch
        {
            return;
        }
        using (doc)
        {
            JsonElement root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return;
            JsonElement idEl = root.TryGetProperty("id", out var id0) ? id0.Clone() : default;
            string cmd = root.TryGetProperty("cmd", out var c) && c.ValueKind == JsonValueKind.String ? c.GetString() ?? "" : "";
            JsonElement args = root.TryGetProperty("args", out var a) ? a.Clone() : default;

            switch (cmd)
            {
                case "drag":
                    ReleaseCapture();
                    SendMessage(Handle, WM_NCLBUTTONDOWN, (IntPtr)HTCAPTION, IntPtr.Zero);
                    Reply(idEl, true, null, null);
                    return;
                case "winMin":
                    WindowState = FormWindowState.Minimized;
                    Reply(idEl, true, null, null);
                    return;
                case "winMax":
                    ToggleMaximize();
                    Reply(idEl, true, null, null);
                    return;
                case "winClose":
                    Close();
                    return;
                case "__click":
                {
                    double x = args.ValueKind == JsonValueKind.Object && args.TryGetProperty("x", out var xp) && xp.TryGetDouble(out double xv) ? xv : 0;
                    double y = args.ValueKind == JsonValueKind.Object && args.TryGetProperty("y", out var yp) && yp.TryGetDouble(out double yv) ? yv : 0;
                    string down = JsonSerializer.Serialize(new { type = "mousePressed", x, y, button = "left", buttons = 1, clickCount = 1 }, BridgeJson);
                    string up = JsonSerializer.Serialize(new { type = "mouseReleased", x, y, button = "left", buttons = 0, clickCount = 1 }, BridgeJson);
                    await _web.CoreWebView2.CallDevToolsProtocolMethodAsync("Input.dispatchMouseEvent", down);
                    await Task.Delay(35);
                    await _web.CoreWebView2.CallDevToolsProtocolMethodAsync("Input.dispatchMouseEvent", up);
                    Reply(idEl, true, new { x, y }, null);
                    return;
                }
                case "__capture":
                {
                    string? outPath = args.ValueKind == JsonValueKind.Object && args.TryGetProperty("path", out var pp) && pp.ValueKind == JsonValueKind.String
                        ? pp.GetString()
                        : null;
                    if (string.IsNullOrWhiteSpace(outPath))
                        outPath = Path.Combine(Path.GetTempPath(), "bewst-capture.png");
                    string? dir = Path.GetDirectoryName(outPath);
                    if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
                    await using (var fs = File.Create(outPath))
                    {
                        await _web.CoreWebView2.CapturePreviewAsync(CoreWebView2CapturePreviewImageFormat.Png, fs);
                    }
                    Reply(idEl, true, new { path = outPath }, null);
                    return;
                }
            }

            try
            {
                object? data = await _bridge.HandleAsync(cmd, args);
                Reply(idEl, true, data, null);
            }
            catch (Exception ex)
            {
                Reply(idEl, false, null, ex.Message);
            }
        }
    }

    private void Reply(JsonElement id, bool ok, object? data, string? error)
    {
        if (!_webReady) return;
        try
        {
            string payload = JsonSerializer.Serialize(new { id, ok, data, error }, BridgeJson);
            _web.CoreWebView2.PostWebMessageAsJson(payload);
        }
        catch { }
    }

    private void ToggleMaximize()
    {
        WindowState = WindowState == FormWindowState.Maximized ? FormWindowState.Normal : FormWindowState.Maximized;
    }

    private void OnWindowStateChanged()
    {
        bool max = WindowState == FormWindowState.Maximized;
        Padding = max ? Padding.Empty : new Padding(1);
        if (_webReady)
        {
            try
            {
                _web.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(new { @event = "maximized", data = max }));
            }
            catch { }
        }
        Invalidate();
    }
}
