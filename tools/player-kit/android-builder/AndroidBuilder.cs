// Windows desktop entry point. Uses the Windows .NET Framework: no Python,
// Android Studio, terminal, administrator account or SDK setup needed first.
// Tool installation is local; SDK licences are shown before acceptance.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

internal static class Program
{
    [STAThread]
    static int Main(string[] args)
    {
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        if (args.Length == 2 && args[0] == "--job-test") return TestJob(args[1]);
        if (!Environment.Is64BitOperatingSystem) { MessageBox.Show("Android setup needs a 64-bit Windows PC (Intel or AMD). Use that PC to create the app for your Android phone.", "64-bit Windows required"); return 1; }
        using (var form = new Builder(args.Length == 2 && args[0] == "--bootstrap-test" ? args[1] :
                                      args.Length == 2 && args[0] == "--smoke-test" ? Path.Combine(Path.GetFullPath(args[1]), "state") : null))
        {
            if (args.Length == 2 && args[0] == "--bootstrap-test") return form.BootstrapTest();
            if (args.Length == 2 && args[0] == "--smoke-test") return form.SmokeTest(args[1]);
            bool created;
            using (var instance = new Mutex(true, "Local\\QilinDoubleDashAndroidBuilder", out created))
            {
                if (!created) { MessageBox.Show("The Android builder is already open."); return 1; }
                Application.Run(form);
            }
        }
        return 0;
    }

    static int TestJob(string python)
    {
        using (var job = new Job())
        using (var process = new Process())
        {
            string script = "import sys,subprocess,time;sys.stdin.readline();p=subprocess.Popen([sys.executable,'-c','import time;time.sleep(30)']);print(p.pid,flush=True);time.sleep(30)";
            process.StartInfo = new ProcessStartInfo(python, "-u -c " + Quote(script)) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true };
            process.Start();
            try
            {
                job.Assign(process); process.StandardInput.WriteLine("start"); process.StandardInput.Flush();
                int pid = int.Parse(process.StandardOutput.ReadLine());
                job.Dispose();
                if (!process.WaitForExit(5000)) return 1;
                try { using (var grandchild = Process.GetProcessById(pid)) return grandchild.WaitForExit(5000) ? 0 : 2; }
                catch (ArgumentException) { return 0; }
            }
            finally { if (!process.HasExited) process.Kill(); }
        }
    }

    // Windows CRT / CommandLineToArgvW quoting, never a shell command.
    internal static string Quote(string value)
    {
        var result = new StringBuilder("\"");
        int slashes = 0;
        foreach (char ch in value)
        {
            if (ch == '\\') { ++slashes; continue; }
            result.Append('\\', ch == '"' ? slashes * 2 + 1 : slashes);
            result.Append(ch); slashes = 0;
        }
        result.Append('\\', slashes * 2); result.Append('"');
        return result.ToString();
    }
}

internal sealed class Builder : Form
{
    readonly string kit = AppDomain.CurrentDomain.BaseDirectory;
    readonly string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "qilin", "mkdd-android-builder");
    readonly JavaScriptSerializer json = new JavaScriptSerializer { MaxJsonLength = 1048576 };
    readonly TextBox disc = new TextBox(), work = new TextBox(), log = new TextBox();
    readonly Label status = new Label(), requirements = new Label(), result = new Label();
    readonly Button install = new Button(), build = new Button(), stop = new Button(), reveal = new Button(), phone = new Button();
    readonly NumericUpDown jobs = new NumericUpDown();
    readonly ProgressBar progress = new ProgressBar();
    readonly Panel details = new Panel();
    readonly Button save = new Button();
    readonly object logLock = new object();
    static readonly string[] KitFiles = {
        "VERSION", "dependencies.json", "android_setup.py", "build-apk.py", "gradle/wrapper/gradle-wrapper.jar",
        "lib/libmkdd_android_kit.a", "desktop-tools/VERSION", "desktop-tools/qilin.exe",
        "desktop-tools/qilin-disc.exe", "desktop-tools/qilin-dsp.exe"
    };
    Process child;
    Job job;
    bool busy, ready, canInstall, smoke;
    volatile bool closing;
    int logWriteFailed;
    bool completeKit = true;
    volatile bool cancelled;
    volatile HttpWebRequest activeDownload;
    string failure;
    readonly List<Button> browseButtons = new List<Button>();
    string apk, pendingApk;
    Tuple<long, long> apkDiscStamp, pendingDiscStamp;
    Tuple<long, long> apkFileStamp, pendingApkFileStamp;
    string operation, lastProject;
    bool restoring;
    string Version { get { return File.Exists(Path.Combine(kit, "VERSION")) ? File.ReadAllText(Path.Combine(kit, "VERSION")).Trim() : "new"; } }
    string logFile { get { return Path.Combine(root, "builder.log"); } }

    public Builder(string rootOverride = null)
    {
        if (rootOverride != null) root = Path.GetFullPath(rootOverride);
        Text = "Set up Double Dash for Android";
        Icon = System.Drawing.Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        Font = new Font("Segoe UI", 10F); BackColor = Color.FromArgb(246, 248, 252);
        ClientSize = new Size(860, 660); MinimumSize = new Size(760, 620);
        StartPosition = FormStartPosition.CenterScreen; AutoScaleMode = AutoScaleMode.Dpi;
        var page = new FlowLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(22), FlowDirection = FlowDirection.TopDown, WrapContents = false, AutoScroll = true };
        Controls.Add(page);
        page.Controls.Add(new Label { Text = "Double Dash for Android", Font = new Font(Font.FontFamily, 22, FontStyle.Bold), AutoSize = true });
        page.Controls.Add(new Label { Text = "Use this Windows PC to create the app for your phone.", AutoSize = true, Margin = new Padding(3, 4, 3, 12) });
        page.Controls.Add(new Label { Text = "PC: 64-bit Windows (Intel / AMD). Phone: Android 13+, ARM64, Vulkan 1.3.\nExperimental Android build. Your game files stay on this PC.", AutoSize = true, Margin = new Padding(3, 0, 3, 14) });

        var game = Card("1  Choose your game (USA, revision 0)", 96); page.Controls.Add(game);
        var gamePath = PathRow(disc, BrowseDisc); gamePath.SetBounds(14, 42, 760, 34); gamePath.Dock = DockStyle.None; gamePath.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right;
        game.Controls.Add(gamePath);

        var create = Card("2  Create the Android app", 136); page.Controls.Add(create);
        requirements.Text = "Setup is automatic. Missing tools are downloaded when you create the app.";
        requirements.SetBounds(14, 39, 755, 24); requirements.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right; create.Controls.Add(requirements);
        build.Text = "Create Android app"; build.SetBounds(14, 78, 205, 38); build.BackColor = Color.FromArgb(218, 233, 253);
        stop.Text = "Stop"; stop.SetBounds(230, 78, 85, 38); create.Controls.Add(build); create.Controls.Add(stop);

        var finish = Card("3  Install on your phone", 164); page.Controls.Add(finish);
        result.Text = "Your app will appear here when it is ready."; result.SetBounds(14, 37, 755, 53); result.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right; finish.Controls.Add(result);
        save.Text = "Save Android app..."; save.SetBounds(14, 103, 190, 36);
        reveal.Text = "Open app folder"; reveal.SetBounds(215, 103, 155, 36);
        phone.Text = "Install by USB..."; phone.SetBounds(381, 103, 155, 36);
        finish.Controls.Add(save); finish.Controls.Add(reveal); finish.Controls.Add(phone);

        var activity = new TableLayoutPanel { Width = 795, Height = 34, ColumnCount = 2, Margin = new Padding(3, 8, 3, 2) };
        activity.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); activity.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 120));
        status.Text = "Choose your own USA game image (.iso, .gcm, .ciso, .gcz, .rvz, .wia or .tgc, also in an archive or in parts)."; status.Dock = DockStyle.Fill;
        progress.Visible = false; progress.Dock = DockStyle.Fill; activity.Controls.Add(status, 0, 0); activity.Controls.Add(progress, 1, 0); page.Controls.Add(activity);
        var options = new LinkLabel { UseMnemonic = false, Text = "Options & build details", AutoSize = true, Margin = new Padding(3, 7, 3, 5) };
        page.Controls.Add(options);
        details.Width = 795; details.Height = 300; details.Visible = false; page.Controls.Add(details);
        details.Controls.Add(new Label { Text = "Custom build folder (leave empty for automatic setup)", AutoSize = true, Location = new Point(0, 0) });
        var workPath = PathRow(work, BrowseWork); workPath.Dock = DockStyle.None; workPath.SetBounds(0, 25, 785, 33); workPath.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right; details.Controls.Add(workPath);
        details.Controls.Add(new Label { Text = "Build jobs:", AutoSize = true, Location = new Point(0, 73) });
        jobs.Minimum = 1; jobs.Maximum = 8; jobs.Value = 2; jobs.SetBounds(85, 68, 52, 30); details.Controls.Add(jobs);
        details.Controls.Add(new Label { Text = "Use 1 on a low-memory PC.", AutoSize = true, Location = new Point(148, 73) });
        install.Text = "Install dependencies"; install.SetBounds(0, 105, 185, 34); details.Controls.Add(install);
        var openLog = new Button { Text = "Open log", Bounds = new Rectangle(195, 105, 110, 34) }; details.Controls.Add(openLog);
        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Both; log.WordWrap = false;
        log.Font = new Font("Consolas", 9F); log.BackColor = Color.White; log.SetBounds(0, 148, 785, 145); log.Anchor = AnchorStyles.Top | AnchorStyles.Left | AnchorStyles.Right; details.Controls.Add(log);
        options.LinkClicked += delegate { details.Visible = !details.Visible; options.Text = details.Visible ? "Hide options & build details" : "Options & build details"; };
        page.SizeChanged += delegate {
            int width = Math.Max(690, page.ClientSize.Width - page.Padding.Horizontal - SystemInformation.VerticalScrollBarWidth - 6);
            game.Width = create.Width = finish.Width = activity.Width = details.Width = width;
        };
        install.Click += delegate { InstallTools(); };
        build.Click += delegate { CreateApp(); };
        stop.Click += delegate { Cancel(); };
        save.Click += delegate { SaveApp(); };
        reveal.Click += delegate { Buttons(); if (reveal.Enabled) Open(Path.GetDirectoryName(apk)); };
        openLog.Click += delegate { if (File.Exists(logFile)) Open(logFile); };
        phone.Click += delegate
        {
            Buttons();
            if (!phone.Enabled) return;
            if (MessageBox.Show(this, "Connect one phone by USB and enable USB debugging in its Developer options. Unlock the phone and accept its authorisation prompt.\n\nPrefer copying the app yourself? Use Save Android app instead.\n\nInstall on the connected phone now?", "Install by USB", MessageBoxButtons.OKCancel) == DialogResult.OK)
            {
                Buttons();
                if (phone.Enabled) StartBackend("install-apk", new[] { "--apk", apk });
            }
        };
        RestoreSettings();
        disc.TextChanged += delegate { SelectionChanged(); };
        work.TextChanged += delegate { SelectionChanged(); };
        jobs.ValueChanged += delegate { if (!restoring) SaveSettings(); };
        AllowDrop = true;
        DragEnter += delegate(object sender, DragEventArgs e) { if (!busy && e.Data.GetDataPresent(DataFormats.FileDrop)) e.Effect = DragDropEffects.Copy; };
        DragDrop += delegate(object sender, DragEventArgs e) { var paths = e.Data.GetData(DataFormats.FileDrop) as string[]; if (!busy && paths != null && paths.Length == 1) disc.Text = paths[0]; };
        Shown += delegate
        {
            if (smoke) return;
            string missing = MissingFile(kit, KitFiles);
            completeKit = missing == null;
            if (!completeKit) { requirements.Text = "Extract the whole Android setup ZIP first."; status.Text = "Missing " + missing + " from the Android setup folder."; Buttons(); return; }
            if (HasCurrentPython()) StartBackend("check", new string[0]);
        };
        FormClosing += delegate(object sender, FormClosingEventArgs e)
        {
            if (busy && MessageBox.Show(this, "Stop the current operation and close?", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) { e.Cancel = true; return; }
            SaveSettings(); closing = true; Cancel();
        };
        Buttons();
    }

    Panel Card(string title, int height)
    {
        var panel = new Panel { Width = 795, Height = height, BackColor = Color.White, Margin = new Padding(3, 0, 3, 10) };
        panel.Controls.Add(new Label { Text = title, AutoSize = true, Font = new Font(Font, FontStyle.Bold), Location = new Point(14, 12) });
        return panel;
    }

    Control PathRow(TextBox box, EventHandler browse)
    {
        var row = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2 };
        row.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); row.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 105));
        box.Dock = DockStyle.Fill; var button = new Button { Text = "Browse...", Dock = DockStyle.Fill }; button.Click += browse; browseButtons.Add(button);
        row.Controls.Add(box, 0, 0); row.Controls.Add(button, 1, 0); return row;
    }

    // What the kit's disc reader takes (README.md's "File types"): the choosers' filter and the check below it.
    static readonly string[] DiscTypes = { ".iso", ".gcm", ".ciso", ".gcz", ".rvz", ".wia", ".tgc", ".zip", ".7z", ".gz", ".xz", ".zst", ".bz2", ".001", ".part1", ".z01" };
    void BrowseDisc(object sender, EventArgs args)
    {
        if (busy) return;
        using (var picker = new OpenFileDialog { Title = "Choose your USA Double Dash disc", Filter = "GameCube disc image|*.iso;*.gcm;*.ciso;*.gcz;*.rvz;*.wia;*.tgc;*.zip;*.7z;*.gz;*.xz;*.zst;*.bz2;*.001;*.part1;*.z01|All files|*.*", CheckFileExists = true })
            if (picker.ShowDialog(this) == DialogResult.OK) { disc.Text = picker.FileName; Buttons(); }
    }
    void BrowseWork(object sender, EventArgs args)
    {
        if (busy) return;
        using (var picker = new FolderBrowserDialog { Description = "Choose a new folder, or your previous Android build folder", ShowNewFolderButton = true })
            if (picker.ShowDialog(this) == DialogResult.OK) work.Text = picker.SelectedPath;
    }
    string Python { get { return Path.Combine(root, "python", "python.exe"); } }
    void Ui(Action action)
    {
        if (closing || IsDisposed || !IsHandleCreated) return;
        try { BeginInvoke((Action)delegate { if (!closing && !IsDisposed) action(); }); }
        catch (InvalidOperationException) { if (!closing && !IsDisposed && IsHandleCreated) throw; }
    }
    void Buttons()
    {
        if (apk != null && (apkFileStamp == null || !apkFileStamp.Equals(AppStamp(apk)) ||
                            apkDiscStamp == null || !apkDiscStamp.Equals(DiscStamp(disc.Text))))
        {
            apk = null; apkDiscStamp = null; apkFileStamp = null;
            result.Text = "Create the app for this game image, then save it to your phone.";
            if (!busy) status.Text = "The game image or app changed. Create the Android app again.";
        }
        foreach (var button in browseButtons) button.Enabled = !busy;
        install.Enabled = !busy && completeKit; disc.ReadOnly = busy; work.ReadOnly = busy; jobs.Enabled = !busy;
        string extension; try { extension = Path.GetExtension(disc.Text).ToLowerInvariant(); } catch (ArgumentException) { extension = ""; }
        build.Enabled = !busy && completeKit && File.Exists(disc.Text) && Array.IndexOf(DiscTypes, extension) >= 0;
        build.Text = failure != null ? "Try again" : apk != null ? "Create again" : "Create Android app";
        stop.Enabled = busy; reveal.Enabled = !busy && apk != null && File.Exists(apk);
        save.Enabled = reveal.Enabled;
        phone.Enabled = reveal.Enabled && canInstall;
    }
    void Busy(bool value) { busy = value; progress.Visible = value; progress.Style = value ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks; Buttons(); }
    void SelectionChanged()
    {
        if (!restoring)
        {
            apk = null; apkDiscStamp = null; apkFileStamp = null; lastProject = null; failure = null;
            result.Text = "Create the app for this game image, then save it to your phone.";
            status.Text = "Choose your game, then click Create Android app.";
            SaveSettings();
        }
        Buttons();
    }
    void Append(string text)
    {
        string displayed = text;
        try
        {
            lock (logLock) { Directory.CreateDirectory(root); File.AppendAllText(logFile, text + Environment.NewLine, Encoding.UTF8); }
            Interlocked.Exchange(ref logWriteFailed, 0);
        }
        catch (IOException error) { displayed = LogFallback(text, error); }
        catch (UnauthorizedAccessException error) { displayed = LogFallback(text, error); }
        Ui(delegate { if (log.TextLength > 150000) log.Text = log.Text.Substring(log.TextLength - 80000); log.AppendText(displayed + Environment.NewLine); });
    }
    string LogFallback(string text, Exception error)
    {
        return Interlocked.Exchange(ref logWriteFailed, 1) == 0
            ? "Could not write the build log: " + error.Message + Environment.NewLine + text : text;
    }
    void Open(string path) { try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); } catch (Exception error) { MessageBox.Show(this, error.Message); } }

    void InstallTools()
    {
        Prepare("install", new string[0]);
    }

    void CreateApp()
    {
        Prepare("create", CreateArguments());
    }

    string[] CreateArguments()
    {
        var args = new List<string> { "--disc", disc.Text, "--jobs", decimal.ToInt32(jobs.Value).ToString(CultureInfo.InvariantCulture) };
        if (!string.IsNullOrWhiteSpace(work.Text)) { args.Add("--work"); args.Add(work.Text); }
        return args.ToArray();
    }

    void Prepare(string action, string[] extra)
    {
        if (busy) return;
        if ((!ready || action == "install") && MessageBox.Show(this,
            "This PC may need several GB of build tools. Setup downloads missing tools automatically and keeps them for next time. Your game is never uploaded.\n\nYou will be asked to review any required Android SDK licence.\n\nContinue?",
            "Prepare this PC", MessageBoxButtons.OKCancel, MessageBoxIcon.Information) != DialogResult.OK) return;
        if (action == "create") SaveSettings();
        if (HasCurrentPython()) { StartBackend(action, extra); return; }
        cancelled = false; failure = null; Busy(true); status.Text = "Preparing this PC for Android setup...";
        Task.Run(delegate
        {
            try { EnsurePython(); Ui(delegate { Busy(false); if (!cancelled) StartBackend(action, extra); else status.Text = "Stopped. Click Create Android app to continue later."; }); }
            catch (Exception error) { Append(error.Message); Ui(delegate { failure = cancelled ? null : error.Message; Busy(false); status.Text = cancelled ? "Stopped. You can retry setup." : "Could not prepare this PC. Open build details and try again."; details.Visible = !cancelled; }); }
        });
    }

    void SaveApp()
    {
        Buttons();
        if (!save.Enabled) return;
        using (var picker = new SaveFileDialog { Title = "Save the app to copy to your phone", FileName = "DoubleDash-Android.apk", Filter = "Android app (*.apk)|*.apk", DefaultExt = "apk", AddExtension = true, OverwritePrompt = true })
        {
            if (picker.ShowDialog(this) != DialogResult.OK) return;
            Buttons();
            if (!save.Enabled) return;
            try {
                if (!string.Equals(Path.GetFullPath(apk), Path.GetFullPath(picker.FileName), StringComparison.OrdinalIgnoreCase))
                    SaveApkCopy(apk, picker.FileName, apkFileStamp);
                status.Text = SavedAppMessage(picker.FileName);
            } catch (Exception error) { MessageBox.Show(this, error.Message, "Could not save the app"); }
        }
    }

    static string SavedAppMessage(string path)
    {
        return "Saved. Copy " + Path.GetFileName(path) + " to your phone and tap it to install.";
    }

    static void SaveApkCopy(string source, string destination, Tuple<long, long> expectedStamp)
    {
        string temporary = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(destination)), ".qilin-apk-" + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            File.Copy(source, temporary, false);
            if (!expectedStamp.Equals(AppStamp(source)))
                throw new IOException("The Android app changed during the copy. Create the app again.");
            PublishFile(temporary, destination);
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }

    static void PublishFile(string source, string destination)
    {
        if (File.Exists(destination)) File.Replace(source, destination, null);
        else File.Move(source, destination);
    }

    static Tuple<long, long> DiscStamp(string path)
    {
        try
        {
            if (!File.Exists(path)) return null;
            var file = new FileInfo(path);
            return Tuple.Create(file.Length, file.LastWriteTimeUtc.Ticks);
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    static Tuple<long, long> AppStamp(string path)
    {
        var stamp = DiscStamp(path);
        return stamp != null && stamp.Item1 > 0 ? stamp : null;
    }

    void RestoreSettings()
    {
        restoring = true;
        try {
            string file = Path.Combine(root, "settings.json");
            if (!File.Exists(file)) return;
            var values = json.Deserialize<Dictionary<string, object>>(File.ReadAllText(file));
            if (values == null) return;
            if (values.ContainsKey("disc")) disc.Text = Convert.ToString(values["disc"]);
            if (values.ContainsKey("work")) work.Text = Convert.ToString(values["work"]);
            int savedJobs;
            if (int.TryParse(Convert.ToString(ProtocolField(values, "jobs"), CultureInfo.InvariantCulture), out savedJobs))
                jobs.Value = Math.Max(1, Math.Min(8, savedJobs));
            lastProject = ProtocolField(values, "project") as string;
            if (values.ContainsKey("version") && Convert.ToString(values["version"]) == Version && values.ContainsKey("apk")) {
                string previous = Convert.ToString(values["apk"]);
                var current = DiscStamp(disc.Text);
                bool legacy = !values.ContainsKey("disc_size") && !values.ContainsKey("disc_modified");
                long length, modified;
                bool matching = current != null &&
                    long.TryParse(Convert.ToString(ProtocolField(values, "disc_size"), CultureInfo.InvariantCulture), out length) &&
                    long.TryParse(Convert.ToString(ProtocolField(values, "disc_modified"), CultureInfo.InvariantCulture), out modified) &&
                    current.Item1 == length && current.Item2 == modified;
                var previousStamp = AppStamp(previous);
                bool legacyApk = !values.ContainsKey("apk_size") && !values.ContainsKey("apk_modified");
                long apkLength, apkModified;
                bool matchingApk = previousStamp != null &&
                    long.TryParse(Convert.ToString(ProtocolField(values, "apk_size"), CultureInfo.InvariantCulture), out apkLength) &&
                    long.TryParse(Convert.ToString(ProtocolField(values, "apk_modified"), CultureInfo.InvariantCulture), out apkModified) &&
                    previousStamp.Item1 == apkLength && previousStamp.Item2 == apkModified;
                if (previousStamp != null && current != null && (legacy || matching) && (legacyApk || matchingApk))
                {
                    apk = previous; apkDiscStamp = current; apkFileStamp = previousStamp; AppReady();
                }
            }
        } catch (Exception error) { Append("Could not restore setup choices: " + error.Message); }
        finally { restoring = false; }
    }
    void SaveSettings()
    {
        string temporary = null;
        try {
            Directory.CreateDirectory(root);
            string file = Path.Combine(root, "settings.json");
            temporary = Path.Combine(root, ".settings-" + Guid.NewGuid().ToString("N") + ".tmp");
            File.WriteAllText(temporary, json.Serialize(new {
                disc = disc.Text, work = work.Text, jobs = (int)jobs.Value, apk = apk, version = Version, project = lastProject,
                disc_size = apkDiscStamp == null ? (long?)null : apkDiscStamp.Item1,
                disc_modified = apkDiscStamp == null ? (long?)null : apkDiscStamp.Item2,
                apk_size = apkFileStamp == null ? (long?)null : apkFileStamp.Item1,
                apk_modified = apkFileStamp == null ? (long?)null : apkFileStamp.Item2
            }), Encoding.UTF8);
            PublishFile(temporary, file);
        } catch (Exception error) { Append("Could not save setup choices: " + error.Message); }
        finally
        {
            if (temporary != null)
            {
                try { File.Delete(temporary); }
                catch (IOException error) { Append("Could not remove temporary setup choices: " + error.Message); }
                catch (UnauthorizedAccessException error) { Append("Could not remove temporary setup choices: " + error.Message); }
            }
        }
    }
    void AppReady()
    {
        result.Text = "Save DoubleDash-Android.apk. Copy it and your game image to your phone.\nTap the APK to install, then open Double Dash, choose your game image and tap Play.";
        status.Text = "Your Android app is ready. Continue with step 3.";
    }

    Dictionary<string, object> PythonDownload()
    {
        var manifest = json.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(kit, "dependencies.json")));
        return (Dictionary<string, object>)manifest["python"];
    }

    bool HasCurrentPython()
    {
        try
        {
            var info = PythonDownload();
            return HasCurrentPython(PythonDigest(info), PythonRuntimeFiles(info));
        }
        catch (Exception) { return false; }  // EnsurePython reports manifest or filesystem errors.
    }

    bool HasCurrentPython(string expected, string[] runtimeFiles)
    {
        string folder = Path.Combine(root, "python");
        string marker = Path.Combine(folder, ".installed-sha256");
        return expected != null && expected.Length == 64 && MissingPythonFile(folder, runtimeFiles) == null &&
               File.Exists(marker) && File.ReadAllText(marker) == expected;
    }

    static string MissingFile(string folder, string[] files)
    {
        foreach (string name in files)
        {
            try { if (new FileInfo(Path.Combine(folder, name)).Length > 0) continue; }
            catch (IOException) {}
            catch (UnauthorizedAccessException) {}
            return name;
        }
        return null;
    }

    static string[] PythonRuntimeFiles(Dictionary<string, object> info)
    {
        var value = ProtocolField(info, "version") as string;
        System.Version release;
        if (!System.Version.TryParse(value, out release) || release.Major != 3 || release.Minor < 10)
            throw new InvalidDataException("The Python download has an invalid or unsupported version.");
        string library = "python" + release.Major.ToString(CultureInfo.InvariantCulture) + release.Minor.ToString(CultureInfo.InvariantCulture);
        return new[] { "python.exe", "python3.dll", library + ".dll", library + ".zip", library + "._pth",
                       "_socket.pyd", "_ssl.pyd", "select.pyd" };
    }

    static string MissingPythonFile(string folder, string[] runtimeFiles)
    {
        string missing = MissingFile(folder, runtimeFiles);
        if (missing != null) return missing;
        foreach (string pattern in new[] { "libssl-*.dll", "libcrypto-*.dll" })
        {
            bool present = false;
            foreach (string path in Directory.EnumerateFiles(folder, pattern))
            {
                if (new FileInfo(path).Length > 0) { present = true; break; }
            }
            if (!present) return pattern;
        }
        return null;
    }

    static void CheckPythonRuntime(string executable)
    {
        string script = "import hashlib, json, ssl, subprocess, urllib.request, zipfile, zlib";
        var options = new ProcessStartInfo(executable, "-I -c " + Program.Quote(script))
        {
            UseShellExecute = false, CreateNoWindow = true
        };
        using (var probe = Process.Start(options))
        {
            if (!probe.WaitForExit(5000))
            {
                probe.Kill();
                probe.WaitForExit(1000);
                throw new InvalidDataException("The staged Python runtime did not respond.");
            }
            if (probe.ExitCode != 0)
                throw new InvalidDataException("The staged Python runtime could not load the modules needed by the Android builder.");
        }
    }

    static string PythonDigest(Dictionary<string, object> info)
    {
        object value;
        string digest = info.TryGetValue("sha256", out value) ? value as string : null;
        if (digest == null || digest.Length != 64)
            throw new InvalidDataException("The Python download has no SHA-256 digest.");
        foreach (char character in digest)
            if (!Uri.IsHexDigit(character)) throw new InvalidDataException("The Python download has an invalid SHA-256 digest.");
        return digest.ToLowerInvariant();
    }

    void EnsurePython()
    {
        if (cancelled) throw new OperationCanceledException("Setup stopped. You can retry it.");
        var python = PythonDownload();
        string expected = PythonDigest(python);
        string[] runtimeFiles = PythonRuntimeFiles(python);
        Uri url;
        object rawUrl;
        if (!python.TryGetValue("url", out rawUrl) || !Uri.TryCreate(rawUrl as string, UriKind.Absolute, out url) ||
            url.Scheme != Uri.UriSchemeHttps || url.Host != "www.python.org")
            throw new InvalidDataException("The Python download information is invalid.");
        if (HasCurrentPython(expected, runtimeFiles)) return;
        Directory.CreateDirectory(root);
        string archive = Path.Combine(root, "python.zip");
        string partial = archive + "." + Guid.NewGuid().ToString("N") + ".part";
        if (!File.Exists(archive) || Hash(archive) != expected)
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            try
            {
                var request = WebRequest.CreateHttp(url); activeDownload = request; request.UserAgent = "Qilin-Android-Builder/1.0"; request.Timeout = 90000; request.ReadWriteTimeout = 90000;
                if (cancelled) throw new OperationCanceledException("Setup stopped. You can retry it.");
                using (var response = request.GetResponse())
                using (var input = response.GetResponseStream())
                using (var output = new FileStream(partial, FileMode.CreateNew, FileAccess.Write))
                {
                    byte[] buffer = new byte[65536]; int count; long received = 0;
                    while ((count = input.Read(buffer, 0, buffer.Length)) > 0)
                    {
                        if (cancelled) throw new Exception("Download stopped.");
                        output.Write(buffer, 0, count); received += count;
                        long total = response.ContentLength;
                        Ui(delegate { status.Text = "Downloading Python: " + (received / 1048576) + " MB"; if (total > 0) { progress.Style = ProgressBarStyle.Blocks; progress.Value = (int)Math.Min(100, received * 100 / total); } });
                    }
                }
                if (Hash(partial) != expected) throw new Exception("The setup download could not be verified. Click Try again to retry.");
                PublishFile(partial, archive);
            }
            finally { activeDownload = null; if (File.Exists(partial)) File.Delete(partial); }
        }
        string stage = Path.Combine(root, ".python-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(stage);
        try
        {
            using (var zip = ZipFile.OpenRead(archive))
            {
                string prefix = Path.GetFullPath(stage) + Path.DirectorySeparatorChar;
                foreach (var entry in zip.Entries)
                {
                    if (cancelled) throw new OperationCanceledException("Setup stopped. You can retry it.");
                    string destination = Path.GetFullPath(Path.Combine(stage, entry.FullName));
                    if (!destination.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) throw new Exception("The Python archive contains an unsafe path.");
                    if (entry.Name.Length == 0) Directory.CreateDirectory(destination);
                    else { Directory.CreateDirectory(Path.GetDirectoryName(destination)); entry.ExtractToFile(destination, false); }
                }
            }
            if (cancelled) throw new OperationCanceledException("Setup stopped. You can retry it.");
            string missing = MissingPythonFile(stage, runtimeFiles);
            if (missing != null) throw new InvalidDataException("The Python archive is missing " + missing + ".");
            CheckPythonRuntime(Path.Combine(stage, "python.exe"));
            if (cancelled) throw new OperationCanceledException("Setup stopped. You can retry it.");
            File.WriteAllText(Path.Combine(stage, ".installed-sha256"), expected);
            string target = Path.Combine(root, "python");
            // Preserve an earlier install until the staged copy is ready.
            string previous = null;
            if (Directory.Exists(target))
            {
                previous = Path.Combine(root, "python-incomplete-" + Guid.NewGuid().ToString("N"));
                Directory.Move(target, previous);
            }
            try { Directory.Move(stage, target); }
            catch
            {
                if (previous != null && !Directory.Exists(target)) Directory.Move(previous, target);
                throw;
            }
            if (previous != null)
            {
                try { Directory.Delete(previous, true); }
                catch (IOException error) { Append("Could not remove the previous Python installation: " + error.Message); }
                catch (UnauthorizedAccessException error) { Append("Could not remove the previous Python installation: " + error.Message); }
            }
        }
        finally
        {
            if (Directory.Exists(stage)) Directory.Delete(stage, true);
        }
    }
    static string Hash(string file) { using (var sha = SHA256.Create()) using (var stream = File.OpenRead(file)) return BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "").ToLowerInvariant(); }

    void StartBackend(string action, string[] extra)
    {
        if (busy) return;
        if (!HasCurrentPython())
        {
            ready = false; canInstall = false;
            status.Text = "Click Install dependencies first.";
            Buttons();
            return;
        }
        operation = action;
        pendingApk = null; pendingApkFileStamp = null;
        pendingDiscStamp = action == "create" ? DiscStamp(disc.Text) : null;
        failure = null; cancelled = false; Busy(true); status.Text = action == "check" ? "Checking this PC..." : "Preparing your Android app...";
        var args = new List<string> { "-X", "utf8", "-u", Path.Combine(kit, "android_setup.py"), action, "--root", root, "--handshake" };
        args.AddRange(extra);
        var command = new StringBuilder(); foreach (string arg in args) { if (command.Length > 0) command.Append(' '); command.Append(Program.Quote(arg)); }
        try
        {
            job = new Job();
            child = new Process { StartInfo = new ProcessStartInfo(Python, command.ToString()) {
                WorkingDirectory = kit, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 } };
            var running = child;
            child.StartInfo.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8";
            child.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e)
            {
                if (e.Data != null) Ui(delegate { if (child == running && !cancelled) Protocol(e.Data); });
            };
            child.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null) Append(e.Data); };
            child.Exited += delegate
            {
                int code;
                try { running.WaitForExit(); code = running.ExitCode; } catch (InvalidOperationException) { return; }
                Ui(delegate
                {
                    if (child != running) return;
                    if (job != null) { job.Dispose(); job = null; }
                    running.Dispose();
                    child = null;
                    CompleteBackend(code);
                });
            };
            child.Start(); job.Assign(child);
            child.BeginOutputReadLine(); child.BeginErrorReadLine();
            child.EnableRaisingEvents = true;
            // Start reading before allowing the backend to run and exit.
            child.StandardInput.WriteLine("start"); child.StandardInput.Flush();
        }
        catch (Exception error)
        {
            if (job != null) { job.Dispose(); job = null; }
            if (child != null) { try { if (!child.HasExited) child.Kill(); } catch (InvalidOperationException) {} child.Dispose(); child = null; }
            Append(error.Message); Busy(false); status.Text = "Could not start the build tools - see log.";
        }
    }

    void CompleteBackend(int code)
    {
        if (cancelled)
            status.Text = "Stopped. Click Create Android app to continue later.";
        else
        {
            if (code != 0)
                failure = failure ?? "Could not finish. Open build details and try again.";
            else if (operation == "create" && pendingApkFileStamp == null)
                failure = failure ?? "The build did not report an Android app. Open build details and try again.";
            else if (operation == "create" && !pendingApkFileStamp.Equals(AppStamp(pendingApk)))
                failure = failure ?? "The Android app changed after the build. Create the app again.";
            else if (operation == "create" && (pendingDiscStamp == null || !pendingDiscStamp.Equals(DiscStamp(disc.Text))))
                failure = failure ?? "The selected game image changed during the build. Create the app again.";

            if (failure != null)
            {
                status.Text = failure;
                details.Visible = true;
            }
            else if (operation == "create")
            {
                apk = pendingApk;
                apkDiscStamp = pendingDiscStamp;
                apkFileStamp = pendingApkFileStamp;
                AppReady();
                SaveSettings();
            }
        }
        pendingApk = null;
        pendingApkFileStamp = null;
        pendingDiscStamp = null;
        Busy(false);
    }

    static object ProtocolField(Dictionary<string, object> item, string name)
    {
        object field;
        return item.TryGetValue(name, out field) ? field : null;
    }

    void Protocol(string line)
    {
        Dictionary<string, object> item;
        try { item = json.Deserialize<Dictionary<string, object>>(line); }
        catch (ArgumentException) { Append(line); return; }
        catch (InvalidOperationException) { Append(line); return; }
        if (item == null) return;
        string type = ProtocolField(item, "type") as string;
        string message = ProtocolField(item, "message") as string;
        if (type == "check")
        {
            object available = ProtocolField(item, "ready");
            if (!(available is bool)) { Append("Ignored an invalid readiness result."); return; }
            ready = (bool)available;
            object usb = ProtocolField(item, "can_install");
            canInstall = usb is bool ? (bool)usb : ready;
            requirements.Text = ready ? "This PC is ready. Your game image will be checked before creating the app." : "Missing tools will be installed automatically when you create the app.";
            if (operation == "check") status.Text = apk != null ? "Your saved Android app is ready. Continue with step 3." : "Choose your game, then click Create Android app.";
            Buttons();
        }
        else if ((type == "status" || type == "error") && message != null) { status.Text = message; if (type == "error") failure = status.Text; Append(message); if (busy && type == "status") { progress.Style = ProgressBarStyle.Marquee; progress.Value = 0; } }
        else if (type == "log" && message != null) Append(message);
        else if (type == "download")
        {
            long total, received;
            if (long.TryParse(Convert.ToString(ProtocolField(item, "total")), out total) && total > 0 &&
                long.TryParse(Convert.ToString(ProtocolField(item, "received")), out received) && received >= 0)
            {
                progress.Style = ProgressBarStyle.Blocks;
                progress.Value = (int)(100m * Math.Min(received, total) / total);
            }
        }
        else if (type == "project")
        {
            string folder = ProtocolField(item, "work") as string;
            if (!string.IsNullOrWhiteSpace(folder)) { lastProject = folder; SaveSettings(); }
        }
        else if (type == "built")
        {
            string built = ProtocolField(item, "apk") as string;
            if (operation != "create") { Append("Ignored a build result outside a create operation."); return; }
            var stamp = AppStamp(built);
            if (stamp == null) { Append("Ignored a build result without a nonempty app."); return; }
            pendingApk = built;
            pendingApkFileStamp = stamp;
        }
        else if (type == "installed" && message != null) { status.Text = message; result.Text = "Installed. Copy your game image to the phone.\nOpen Double Dash, choose your game image, then tap Play."; }
        else if (type == "license")
        {
            string terms = ProtocolField(item, "text") as string;
            var running = child;
            if (string.IsNullOrEmpty(terms) || running == null) return;
            bool accept;
            using (var dialog = new Licence(terms)) accept = dialog.ShowDialog(this) == DialogResult.OK;
            if (child != running || cancelled) return;
            try { running.StandardInput.WriteLine(accept ? "accept" : "decline"); running.StandardInput.Flush(); }
            catch (Exception error) { Append(error.Message); }
        }
    }
    void Cancel() { cancelled = true; var download = activeDownload; if (download != null) download.Abort(); if (job != null) { job.Dispose(); job = null; } }

    public int BootstrapTest()
    {
        try { EnsurePython(); return File.Exists(Python) ? 0 : 1; }
        catch (Exception error) { Console.Error.WriteLine(error.Message); return 1; }
    }

    public int SmokeTest(string folder)
    {
        disc.Clear(); apk = null; failure = null; Buttons();
        smoke = true; Directory.CreateDirectory(folder); ShowInTaskbar = false; Opacity = 0; Show(); Application.DoEvents();
        if (build.Enabled || stop.Enabled || save.Enabled || reveal.Enabled || details.Visible) return 1;
        using (var initial = new Bitmap(Width, Height)) { DrawToBitmap(initial, new Rectangle(Point.Empty, Size)); initial.Save(Path.Combine(folder, "android-builder-setup.png")); }
        string fake = Path.Combine(folder, "example disc & unicode-\u00e9.iso"); File.WriteAllText(fake, "test"); disc.Text = fake;
        if (!build.Enabled) return 2;  // tool setup is automatic, never an extra prerequisite
        jobs.Value = 3.0m;
        if (CreateArguments()[3] != "3") return 16;
        jobs.Value = 2;
        if (!SavedAppMessage(Path.Combine(folder, "renamed Android app.apk")).Contains("renamed Android app.apk")) return 17;
        Busy(true); if (build.Enabled || install.Enabled || !stop.Enabled) return 3;
        Busy(false); Protocol("{\"type\":\"check\",\"ready\":false,\"missing\":[\"Java 17\"]}"); if (!build.Enabled || save.Enabled) return 4;
        Protocol("{\"type\":\"check\",\"ready\":true,\"missing\":[]}");
        string testApp = Path.Combine(folder, "DoubleDash-Android.apk"); File.WriteAllText(testApp, "synthetic test, not an APK");
        string eventLine = json.Serialize(new { type = "built", apk = testApp });
        operation = "check";
        Protocol(eventLine);
        if (pendingApk != null || save.Enabled) return 7;
        operation = "create";
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        if (apk != null || save.Enabled) return 8;
        CompleteBackend(1);
        if (apk != null || save.Enabled) return 9;

        failure = null;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        File.AppendAllText(fake, " changed during a build");
        CompleteBackend(0);
        if (apk != null || save.Enabled || failure == null || !failure.Contains("changed during the build")) return 14;

        failure = null;
        details.Visible = false;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        CompleteBackend(0);
        if (!save.Enabled || !reveal.Enabled || !phone.Enabled) return 5;
        Protocol("{\"type\":\"check\",\"ready\":false,\"can_install\":true}");
        if (ready || !phone.Enabled) return 35;
        Protocol("{\"type\":\"check\",\"ready\":true,\"can_install\":false}");
        if (!ready || phone.Enabled) return 36;
        Protocol("{\"type\":\"check\",\"ready\":true,\"missing\":[]}");
        StartBackend("install-apk", new[] { "--apk", testApp });
        if (ready || phone.Enabled || busy || !save.Enabled || !status.Text.Contains("Install dependencies")) return 18;

        lastProject = folder;
        string settings = Path.Combine(root, "settings.json");
        string olderFile = settings + ".new";
        File.WriteAllText(olderFile, "keep this separate file");
        SaveSettings();
        if (!File.Exists(olderFile) || File.ReadAllText(olderFile) != "keep this separate file") return 10;
        var malformed = json.Deserialize<Dictionary<string, object>>(File.ReadAllText(settings));
        malformed["jobs"] = "not a number";
        File.WriteAllText(settings, json.Serialize(malformed));
        using (var restored = new Builder(root))
        {
            if (restored.jobs.Value != 2 || restored.lastProject != folder) return 11;
            if (restored.disc.Text != fake || restored.apk != testApp || !restored.save.Enabled) return 6;
        }
        malformed.Remove("apk_size");
        malformed.Remove("apk_modified");
        File.WriteAllText(settings, json.Serialize(malformed));
        using (var legacy = new Builder(root)) { if (legacy.apk != testApp || !legacy.save.Enabled) return 31; }
        using (var image = new Bitmap(Width, Height)) { DrawToBitmap(image, new Rectangle(Point.Empty, Size)); image.Save(Path.Combine(folder, "android-builder.png")); }
        work.Text = Path.Combine(folder, "another project");
        if (apk != null || lastProject != null || save.Enabled || !status.Text.Contains("click Create Android app")) return 13;
        failure = null;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        CompleteBackend(0);
        File.AppendAllText(fake, "new image contents");
        using (var changed = new Builder(root)) { if (changed.apk != null || changed.save.Enabled) return 12; }
        Buttons();
        if (apk != null || save.Enabled || reveal.Enabled || phone.Enabled) return 15;

        failure = null;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        var reportedStamp = AppStamp(testApp);
        File.AppendAllText(testApp, " replacement after build result");
        CompleteBackend(0);
        if (apk != null || save.Enabled || failure == null || !failure.Contains("changed after the build")) return 24;

        string savedApp = Path.Combine(folder, "existing export.apk");
        File.WriteAllText(savedApp, "previous export");
        try { SaveApkCopy(testApp, savedApp, reportedStamp); return 25; }
        catch (IOException) { }
        if (File.ReadAllText(savedApp) != "previous export" || Directory.GetFiles(folder, ".qilin-apk-*.tmp").Length != 0) return 26;

        failure = null;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        CompleteBackend(0);
        if (!save.Enabled) return 27;
        File.AppendAllText(testApp, " replacement after saving setup choices");
        using (var changed = new Builder(root)) { if (changed.apk != null || changed.save.Enabled) return 28; }
        Buttons();
        if (apk != null || save.Enabled || reveal.Enabled || phone.Enabled) return 29;

        File.WriteAllText(testApp, "");
        failure = null;
        pendingDiscStamp = DiscStamp(fake);
        Busy(true);
        Protocol(eventLine);
        CompleteBackend(0);
        if (apk != null || save.Enabled || failure == null || !failure.Contains("did not report")) return 30;

        string kitFixture = Path.Combine(folder, "kit");
        foreach (string name in KitFiles)
        {
            string destination = Path.Combine(kitFixture, name);
            Directory.CreateDirectory(Path.GetDirectoryName(destination));
            File.WriteAllText(destination, "fixture");
        }
        File.WriteAllText(Path.Combine(kitFixture, "desktop-tools/qilin-dsp.exe"), "");
        if (MissingFile(kitFixture, KitFiles) != "desktop-tools/qilin-dsp.exe") return 19;
        File.WriteAllText(Path.Combine(kitFixture, "desktop-tools/qilin-dsp.exe"), "fixture");
        if (MissingFile(kitFixture, KitFiles) != null) return 20;

        string[] pythonFiles = PythonRuntimeFiles(new Dictionary<string, object> { { "version", "3.13.11" } });
        string runtime = Path.Combine(root, "python");
        Directory.CreateDirectory(runtime);
        string digest = new string('a', 64);
        File.WriteAllText(Path.Combine(runtime, ".installed-sha256"), digest);
        File.WriteAllText(Path.Combine(runtime, "python.exe"), "fixture only");
        if (HasCurrentPython(digest, pythonFiles)) return 21;
        foreach (string name in pythonFiles) File.WriteAllText(Path.Combine(runtime, name), "fixture only");
        if (HasCurrentPython(digest, pythonFiles)) return 32;
        File.WriteAllText(Path.Combine(runtime, "libssl-3.dll"), "fixture only");
        File.WriteAllText(Path.Combine(runtime, "libcrypto-3.dll"), "fixture only");
        if (!HasCurrentPython(digest, pythonFiles)) return 22;
        File.Delete(Path.Combine(runtime, "_ssl.pyd"));
        if (HasCurrentPython(digest, pythonFiles)) return 33;
        File.WriteAllText(Path.Combine(runtime, "_ssl.pyd"), "fixture only");
        File.WriteAllText(Path.Combine(runtime, "libcrypto-3.dll"), "");
        if (HasCurrentPython(digest, pythonFiles)) return 34;
        File.WriteAllText(Path.Combine(runtime, "libcrypto-3.dll"), "fixture only");
        File.WriteAllText(Path.Combine(runtime, "python313.zip"), "");
        if (HasCurrentPython(digest, pythonFiles)) return 23;
        File.Delete(fake); File.Delete(testApp); return 0;
    }
}

internal sealed class Licence : Form
{
    public Licence(string text)
    {
        Text = "Review Android SDK licence"; Font = new Font("Segoe UI", 10); Size = new Size(740, 620); MinimumSize = Size; StartPosition = FormStartPosition.CenterParent;
        var terms = new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical, Dock = DockStyle.Fill, Text = text.Replace("\n", Environment.NewLine) };
        var buttons = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 48, FlowDirection = FlowDirection.RightToLeft };
        var accept = new Button { Text = "Accept licence and continue", DialogResult = DialogResult.OK, AutoSize = true };
        var decline = new Button { Text = "Decline", DialogResult = DialogResult.Cancel, AutoSize = true };
        buttons.Controls.Add(accept); buttons.Controls.Add(decline); Controls.Add(terms); Controls.Add(buttons);
        CancelButton = decline; AcceptButton = decline; // no implicit acceptance with Enter
    }
}

internal sealed class Job : IDisposable
{
    [StructLayout(LayoutKind.Sequential)] struct Limits { public long processTime, jobTime; public uint flags; public UIntPtr min, max; public uint processes; public UIntPtr affinity; public uint priority, scheduling; }
    [StructLayout(LayoutKind.Sequential)] struct Io { public ulong reads, writes, other, readBytes, writeBytes, otherBytes; }
    [StructLayout(LayoutKind.Sequential)] struct Extended { public Limits basic; public Io io; public UIntPtr processMemory, jobMemory, peakProcess, peakJob; }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern IntPtr CreateJobObject(IntPtr attributes, string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetInformationJobObject(IntPtr job, int type, ref Extended info, uint size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    IntPtr handle;
    public Job()
    {
        handle = CreateJobObject(IntPtr.Zero, null); var info = new Extended(); info.basic.flags = 0x2000;
        if (handle == IntPtr.Zero || !SetInformationJobObject(handle, 9, ref info, (uint)Marshal.SizeOf(info))) { Dispose(); throw new Exception("Could not create the background build job."); }
    }
    public void Assign(Process process) { if (!AssignProcessToJobObject(handle, process.Handle)) throw new Exception("Could not contain the background tools; the operation was stopped."); }
    public void Dispose() { if (handle != IntPtr.Zero) { CloseHandle(handle); handle = IntPtr.Zero; } }
}
