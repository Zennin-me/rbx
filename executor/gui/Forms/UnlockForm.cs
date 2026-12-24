using System.Diagnostics;
using System.Drawing;
using System.Windows.Forms;
using bewst.me.Services;

namespace bewst.me.Forms;

/// <summary>
/// Licence unlock for release loaders. The CLI owns the wire contract; this
/// window only shows the locker link, polls the claim endpoint and redeems the
/// key the server issues. Dev loaders never construct it.
/// </summary>
public sealed class UnlockForm : Form
{
    private static readonly Color Ink = Color.FromArgb(236, 236, 241);
    private static readonly Color Muted = Color.FromArgb(150, 152, 162);
    private static readonly Color Accent = Color.FromArgb(198, 166, 100);
    private static readonly Color Surface = Color.FromArgb(21, 22, 28);

    private readonly string _cliPath;
    private readonly Label _headline = new();
    private readonly Label _status = new();
    private readonly LinkLabel _link = new();
    private readonly Button _retry = new();
    private readonly Button _quit = new();
    private readonly System.Windows.Forms.Timer _timer = new() { Interval = 2000 };

    private string _nonce = "";
    private string _url = "";
    private DateTime _deadline = DateTime.MinValue;
    private bool _busy;
    private bool _finished;

    public UnlockForm(string cliPath)
    {
        _cliPath = cliPath;
        SuspendLayout();
        Text = "bewst.me";
        FormBorderStyle = FormBorderStyle.FixedDialog;
        StartPosition = FormStartPosition.CenterScreen;
        MaximizeBox = false;
        MinimizeBox = false;
        ShowIcon = false;
        ClientSize = new Size(464, 258);
        BackColor = Surface;
        ForeColor = Ink;
        Font = new Font("Segoe UI", 9.5f);

        _headline.Text = "bewst.me";
        _headline.Font = new Font("Segoe UI Semibold", 14f);
        _headline.ForeColor = Ink;
        _headline.AutoSize = true;
        _headline.Location = new Point(24, 20);

        var kicker = new Label
        {
            Text = "UNLOCK REQUIRED",
            Font = new Font("Segoe UI Semibold", 8f),
            ForeColor = Accent,
            AutoSize = true,
            Location = new Point(26, 54),
        };

        _status.Text = "Starting the unlock session...";
        _status.ForeColor = Muted;
        _status.AutoSize = false;
        _status.Location = new Point(26, 82);
        _status.Size = new Size(412, 84);

        _link.Text = "";
        _link.LinkColor = Accent;
        _link.ActiveLinkColor = Ink;
        _link.VisitedLinkColor = Accent;
        _link.AutoSize = true;
        _link.Location = new Point(26, 170);
        _link.Visible = false;
        _link.LinkClicked += (_, _) => OpenUrl();

        _retry.Text = "Try again";
        _retry.FlatStyle = FlatStyle.Flat;
        _retry.ForeColor = Ink;
        _retry.BackColor = Color.FromArgb(32, 33, 41);
        _retry.FlatAppearance.BorderColor = Color.FromArgb(56, 58, 68);
        _retry.Size = new Size(104, 30);
        _retry.Location = new Point(226, 204);
        _retry.Click += async (_, _) => await RestartAsync();

        _quit.Text = "Quit";
        _quit.FlatStyle = FlatStyle.Flat;
        _quit.ForeColor = Ink;
        _quit.BackColor = Color.FromArgb(32, 33, 41);
        _quit.FlatAppearance.BorderColor = Color.FromArgb(56, 58, 68);
        _quit.Size = new Size(104, 30);
        _quit.Location = new Point(338, 204);
        _quit.Click += (_, _) =>
        {
            DialogResult = DialogResult.Cancel;
            Close();
        };

        Controls.Add(_headline);
        Controls.Add(kicker);
        Controls.Add(_status);
        Controls.Add(_link);
        Controls.Add(_retry);
        Controls.Add(_quit);
        ResumeLayout(false);

        _timer.Tick += async (_, _) => await PollOnceAsync();
    }

    protected override async void OnShown(EventArgs e)
    {
        base.OnShown(e);
        await StartAsync();
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing) _timer.Dispose();
        base.Dispose(disposing);
    }

    private void OpenUrl()
    {
        if (string.IsNullOrWhiteSpace(_url)) return;
        try
        {
            Process.Start(new ProcessStartInfo(_url) { UseShellExecute = true });
        }
        catch (Exception)
        {
            _status.Text = "Could not open a browser. Open this link yourself:\n" + _url;
        }
    }

    private async Task RestartAsync()
    {
        if (_finished) return;
        _timer.Stop();
        _nonce = "";
        _url = "";
        _link.Visible = false;
        await StartAsync();
    }

    private async Task StartAsync()
    {
        if (_finished) return;
        _retry.Enabled = false;
        _status.Text = "Starting the unlock session...";

        BeginResult begin = await Task.Run(() => AuthFlow.Begin(_cliPath));
        if (_finished) return;

        switch (begin.Status)
        {
            case "premium":
                Finish();
                return;
            case "ok":
                _nonce = begin.Nonce;
                _url = begin.Url;
                _link.Text = "Open the unlock page";
                _link.Visible = true;
                _deadline = DateTime.UtcNow.AddSeconds(300);
                _retry.Enabled = true;
                _status.Text = begin.Opened
                    ? "Complete the tasks in the browser tab that just opened.\nThis window unlocks itself once they finish."
                    : "Open the unlock page below, complete the tasks, then wait here.";
                _timer.Start();
                return;
            case "outdated":
                _status.Text = "This build is out of date.\nDownload the latest loader from bewst.me and try again.";
                return;
            default:
                _retry.Enabled = true;
                _status.Text = "Could not reach the licence server.\nCheck your connection and try again.";
                return;
        }
    }

    private async Task PollOnceAsync()
    {
        if (_finished || _busy || _nonce.Length == 0) return;
        if (DateTime.UtcNow > _deadline)
        {
            _timer.Stop();
            _nonce = "";
            _retry.Enabled = true;
            _status.Text = "That unlock link expired.\nPress Try again for a fresh one.";
            return;
        }

        _busy = true;
        try
        {
            PollResult poll = await Task.Run(() => AuthFlow.Poll(_cliPath, _nonce));
            if (_finished) return;

            if (poll.Status == "ready" && poll.Key.Length > 0)
            {
                _timer.Stop();
                _status.Text = "Key issued. Verifying with the server...";
                string redeemed = await Task.Run(() => AuthFlow.Redeem(_cliPath, poll.Key));
                if (_finished) return;
                if (redeemed == "ok")
                {
                    Finish();
                    return;
                }
                _nonce = "";
                _retry.Enabled = true;
                _status.Text = redeemed == "rejected"
                    ? "The server rejected that key.\nPress Try again for a fresh unlock."
                    : "Could not verify the key.\nCheck your connection and try again.";
                return;
            }

            if (poll.Status == "failed" || poll.Status == "outdated")
            {
                _timer.Stop();
                _nonce = "";
                _retry.Enabled = true;
                _status.Text = poll.Status == "outdated"
                    ? "This build is out of date.\nDownload the latest loader from bewst.me."
                    : "That unlock link can no longer be used.\nPress Try again for a fresh one.";
                return;
            }

            int left = Math.Max(0, (int)(_deadline - DateTime.UtcNow).TotalSeconds);
            _status.Text = $"Waiting for the tasks to finish... {left}s left.\nKeep the task page and the return page in the same browser profile.";
        }
        finally
        {
            _busy = false;
        }
    }

    private void Finish()
    {
        _finished = true;
        _timer.Stop();
        DialogResult = DialogResult.OK;
        Close();
    }
}
