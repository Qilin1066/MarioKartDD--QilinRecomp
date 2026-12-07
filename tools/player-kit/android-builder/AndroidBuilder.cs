// Windows desktop entry point. Uses the Windows .NET Framework: no Python,
// Android Studio, terminal, administrator account or SDK setup needed first.
// Tool installation is local; SDK licences are shown before acceptance.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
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
        using (var form = new Builder(args.Length == 2 && args[0] == "--bootstrap-test" ? args[1] : null))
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
    readonly Label status = new Label(), requirements = new Label();
    readonly Button install = new Button(), build = new Button(), stop = new Button(), reveal = new Button(), phone = new Button();
    readonly NumericUpDown jobs = new NumericUpDown();
    readonly ProgressBar progress = new ProgressBar();
    readonly object logLock = new object();
    Process child;
    Job job;
    bool busy, ready, closing, smoke;
    bool completeKit = true;
    volatile bool cancelled;
    volatile HttpWebRequest activeDownload;
    string failure;
    readonly List<Button> browseButtons = new List<Button>();
    string apk;
    string logFile { get { return Path.Combine(root, "builder.log"); } }

    public Builder(string rootOverride = null)
    {
        if (rootOverride != null) root = Path.GetFullPath(rootOverride);
        Text = "Build Double Dash for Android";
        Font = new Font("Segoe UI", 10F); BackColor = Color.FromArgb(246, 248, 252);
        ClientSize = new Size(830, 680); MinimumSize = new Size(760, 640);
        StartPosition = FormStartPosition.CenterScreen; AutoScaleMode = AutoScaleMode.Dpi;
        var page = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(22), ColumnCount = 1, RowCount = 11 };
        page.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        int[] heights = { 42, 48, 65, 30, 38, 30, 38, 44, 35, 0, 46 };
        foreach (int height in heights) page.RowStyles.Add(height == 0 ? new RowStyle(SizeType.Percent, 100) : new RowStyle(SizeType.Absolute, height));
        Controls.Add(page);
        page.Controls.Add(new Label { Text = "Double Dash for Android", Font = new Font(Font.FontFamily, 19, FontStyle.Bold), AutoSize = true }, 0, 0);
        page.Controls.Add(new Label { Text = "Build your personal APK from your own USA disc (GM4E01, revision 0).\nPhone requirements: Android 13+, ARM64 and Vulkan 1.3.", Dock = DockStyle.Fill }, 0, 1);
        var setup = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2 };
        setup.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); setup.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 190));
        requirements.Text = "1. Build tools\nClick Install dependencies to check and set up this computer.";
        requirements.Dock = DockStyle.Fill; setup.Controls.Add(requirements, 0, 0);
        install.Text = "Install dependencies"; install.Dock = DockStyle.Fill; install.Height = 35;
        setup.Controls.Add(install, 1, 0); page.Controls.Add(setup, 0, 2);
        page.Controls.Add(new Label { Text = "2. Choose your disc image", AutoSize = true }, 0, 3);
        page.Controls.Add(PathRow(disc, BrowseDisc), 0, 4);
        page.Controls.Add(new Label { Text = "3. Build folder - failed builds can be resumed here", AutoSize = true }, 0, 5);
        work.Text = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "DoubleDashAndroid", "build-" + (File.Exists(Path.Combine(kit, "VERSION")) ? File.ReadAllText(Path.Combine(kit, "VERSION")).Trim() : "new"));
        page.Controls.Add(PathRow(work, BrowseWork), 0, 6);
        var actions = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false };
        build.Text = "Build APK"; build.Width = 145; build.Height = 34; build.BackColor = Color.FromArgb(218, 233, 253);
        stop.Text = "Stop"; stop.Width = 85; stop.Height = 34;
        actions.Controls.Add(build); actions.Controls.Add(stop);
        actions.Controls.Add(new Label { Text = "Build jobs:", AutoSize = true, Margin = new Padding(16, 8, 0, 0) });
        jobs.Minimum = 1; jobs.Maximum = 8; jobs.Value = 2; jobs.Width = 50; jobs.Margin = new Padding(5, 5, 0, 0);
        actions.Controls.Add(jobs);
        actions.Controls.Add(new Label { Text = "Use 1 on a low-memory PC.", AutoSize = true, Margin = new Padding(10, 8, 0, 0) });
        page.Controls.Add(actions, 0, 7);
        var activity = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2 };
        activity.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); activity.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 135));
        status.Text = "Ready to set up. Your disc is never uploaded."; status.Dock = DockStyle.Fill;
        progress.Dock = DockStyle.Fill; activity.Controls.Add(status, 0, 0); activity.Controls.Add(progress, 1, 0); page.Controls.Add(activity, 0, 8);
        log.Multiline = true; log.ReadOnly = true; log.ScrollBars = ScrollBars.Both; log.WordWrap = false;
        log.Font = new Font("Consolas", 9F); log.BackColor = Color.White; log.Dock = DockStyle.Fill;
        page.Controls.Add(log, 0, 9);
        var results = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false };
        reveal.Text = "Open APK folder"; reveal.Width = 155; reveal.Height = 34;
        phone.Text = "Install on phone"; phone.Width = 155; phone.Height = 34;
        var openLog = new Button { Text = "Open log", Width = 110, Height = 34 };
        results.Controls.Add(reveal); results.Controls.Add(phone); results.Controls.Add(openLog); page.Controls.Add(results, 0, 10);
        install.Click += delegate { InstallTools(); };
        build.Click += delegate { StartBackend("build", new[] { "--disc", disc.Text, "--work", work.Text, "--jobs", jobs.Value.ToString() }); };
        stop.Click += delegate { Cancel(); };
        reveal.Click += delegate { Open(Path.GetDirectoryName(apk)); };
        openLog.Click += delegate { if (File.Exists(logFile)) Open(logFile); };
        phone.Click += delegate
        {
            if (MessageBox.Show(this, "Connect your phone by USB, enable USB debugging, and accept the phone's authorisation prompt.\n\nInstall your APK on the connected phone?", "Install on phone", MessageBoxButtons.OKCancel) == DialogResult.OK)
                StartBackend("install-apk", new[] { "--apk", apk });
        };
        disc.TextChanged += delegate { Buttons(); };
        AllowDrop = true;
        DragEnter += delegate(object sender, DragEventArgs e) { if (!busy && e.Data.GetDataPresent(DataFormats.FileDrop)) e.Effect = DragDropEffects.Copy; };
        DragDrop += delegate(object sender, DragEventArgs e) { var paths = e.Data.GetData(DataFormats.FileDrop) as string[]; if (!busy && paths != null && paths.Length == 1) disc.Text = paths[0]; };
        Shown += delegate
        {
            if (smoke) return;
            completeKit = File.Exists(Path.Combine(kit, "VERSION")) && File.Exists(Path.Combine(kit, "dependencies.json")) &&
                          File.Exists(Path.Combine(kit, "android_setup.py")) && File.Exists(Path.Combine(kit, "lib", "libmkdd_android_kit.a")) &&
                          File.Exists(Path.Combine(kit, "desktop-tools", "qilin.exe"));
            if (!completeKit) { requirements.Text = "Extract the complete Android Windows ZIP first."; status.Text = "Open the builder from the extracted folder, not from inside the ZIP."; Buttons(); return; }
            if (File.Exists(Python)) StartBackend("check", new string[0]);
        };
        FormClosing += delegate(object sender, FormClosingEventArgs e)
        {
            if (busy && MessageBox.Show(this, "Stop the current operation and close?", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes) { e.Cancel = true; return; }
            closing = true; Cancel();
        };
        Buttons();
    }

    Control PathRow(TextBox box, EventHandler browse)
    {
        var row = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2 };
        row.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100)); row.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 105));
        box.Dock = DockStyle.Fill; var button = new Button { Text = "Browse...", Dock = DockStyle.Fill }; button.Click += browse; browseButtons.Add(button);
        row.Controls.Add(box, 0, 0); row.Controls.Add(button, 1, 0); return row;
    }

    void BrowseDisc(object sender, EventArgs args)
    {
        if (busy) return;
        using (var picker = new OpenFileDialog { Title = "Choose your USA Double Dash disc", Filter = "GameCube disc image|*.iso;*.gcm;*.ciso", CheckFileExists = true })
            if (picker.ShowDialog(this) == DialogResult.OK) disc.Text = picker.FileName;
    }
    void BrowseWork(object sender, EventArgs args)
    {
        if (busy) return;
        using (var picker = new FolderBrowserDialog { Description = "Choose a new folder, or your previous Android build folder", ShowNewFolderButton = true })
            if (picker.ShowDialog(this) == DialogResult.OK) work.Text = picker.SelectedPath;
    }
    string Python { get { return Path.Combine(root, "python", "python.exe"); } }
    void Ui(Action action) { if (!closing && !IsDisposed && IsHandleCreated) BeginInvoke(action); }
    void Buttons()
    {
        foreach (var button in browseButtons) button.Enabled = !busy;
        install.Enabled = !busy && completeKit; disc.ReadOnly = busy; work.ReadOnly = busy; jobs.Enabled = !busy;
        build.Enabled = !busy && ready && File.Exists(disc.Text);
        stop.Enabled = busy; reveal.Enabled = !busy && apk != null && File.Exists(apk);
        phone.Enabled = reveal.Enabled && ready;
    }
    void Busy(bool value) { busy = value; progress.Style = value ? ProgressBarStyle.Marquee : ProgressBarStyle.Blocks; Buttons(); }
    void Append(string text)
    {
        lock (logLock) { Directory.CreateDirectory(root); File.AppendAllText(logFile, text + Environment.NewLine, Encoding.UTF8); }
        Ui(delegate { if (log.TextLength > 150000) log.Text = log.Text.Substring(log.TextLength - 80000); log.AppendText(text + Environment.NewLine); });
    }
    void Open(string path) { try { Process.Start(new ProcessStartInfo(path) { UseShellExecute = true }); } catch (Exception error) { MessageBox.Show(this, error.Message); } }

    void InstallTools()
    {
        if (busy) return;
        if (MessageBox.Show(this, "Download and install the missing build tools into:\n" + root +
            "\n\nThis can use several GB and needs an internet connection. Existing complete Java/SDK installations can be reused. You will be shown any required Google SDK licence for review.\n\nContinue?",
            "Install dependencies", MessageBoxButtons.OKCancel, MessageBoxIcon.Information) != DialogResult.OK) return;
        cancelled = false; ready = false; Busy(true); status.Text = "Preparing Python for the builder...";
        Task.Run(delegate
        {
            try { EnsurePython(); Ui(delegate { Busy(false); if (!cancelled) StartBackend("install", new string[0]); else status.Text = "Stopped. You can retry setup."; }); }
            catch (Exception error) { Append(error.Message); Ui(delegate { Busy(false); status.Text = cancelled ? "Stopped. You can retry setup." : "Setup failed - see log."; }); }
        });
    }

    void EnsurePython()
    {
        var manifest = json.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(kit, "dependencies.json")));
        var python = (Dictionary<string, object>)manifest["python"];
        string expected = (string)python["sha256"], url = (string)python["url"];
        if (expected.Length != 64 || new Uri(url).Scheme != "https" || new Uri(url).Host != "www.python.org") throw new Exception("The Python download information is invalid.");
        string marker = Path.Combine(root, "python", ".installed-sha256");
        if (File.Exists(Python) && File.Exists(marker) && File.ReadAllText(marker) == expected) return;
        Directory.CreateDirectory(root);
        string archive = Path.Combine(root, "python.zip"), partial = archive + ".part";
        if (!File.Exists(archive) || Hash(archive) != expected)
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            try
            {
                var request = WebRequest.CreateHttp(url); activeDownload = request; request.UserAgent = "Qilin-Android-Builder/1.0"; request.Timeout = 90000; request.ReadWriteTimeout = 90000;
                using (var response = request.GetResponse())
                using (var input = response.GetResponseStream())
                using (var output = File.Create(partial))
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
                if (Hash(partial) != expected) throw new Exception("Python failed its SHA-256 check. Click Install dependencies to retry.");
                if (File.Exists(archive)) File.Delete(archive); File.Move(partial, archive);
            }
            finally { activeDownload = null; if (File.Exists(partial)) File.Delete(partial); }
        }
        string stage = Path.Combine(root, ".python-" + Guid.NewGuid().ToString("N")); Directory.CreateDirectory(stage);
        using (var zip = ZipFile.OpenRead(archive))
        {
            string prefix = Path.GetFullPath(stage) + Path.DirectorySeparatorChar;
            foreach (var entry in zip.Entries)
            {
                if (cancelled) throw new Exception("Setup stopped. You can retry it.");
                string destination = Path.GetFullPath(Path.Combine(stage, entry.FullName));
                if (!destination.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) throw new Exception("The Python archive contains an unsafe path.");
                if (entry.Name.Length == 0) Directory.CreateDirectory(destination);
                else { Directory.CreateDirectory(Path.GetDirectoryName(destination)); entry.ExtractToFile(destination, false); }
            }
        }
        if (!File.Exists(Path.Combine(stage, "python.exe"))) throw new Exception("Python could not be installed.");
        File.WriteAllText(Path.Combine(stage, ".installed-sha256"), expected);
        string target = Path.Combine(root, "python");
        // Preserve any incomplete previous install. Only these explicit paths
        // inside the builder's own tools folder are moved, with no shell.
        if (Directory.Exists(target)) Directory.Move(target, Path.Combine(root, "python-incomplete-" + Guid.NewGuid().ToString("N")));
        Directory.Move(stage, target);
    }
    static string Hash(string file) { using (var sha = SHA256.Create()) using (var stream = File.OpenRead(file)) return BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "").ToLowerInvariant(); }

    void StartBackend(string action, string[] extra)
    {
        if (busy) return;
        if (!File.Exists(Python)) { status.Text = "Click Install dependencies first."; return; }
        if (action == "build") apk = null;
        failure = null; cancelled = false; Busy(true); status.Text = action == "check" ? "Checking build tools..." : "Starting " + action + "...";
        var args = new List<string> { "-X", "utf8", "-u", Path.Combine(kit, "android_setup.py"), action, "--root", root, "--handshake" };
        args.AddRange(extra);
        var command = new StringBuilder(); foreach (string arg in args) { if (command.Length > 0) command.Append(' '); command.Append(Program.Quote(arg)); }
        try
        {
            job = new Job();
            child = new Process { StartInfo = new ProcessStartInfo(Python, command.ToString()) {
                WorkingDirectory = kit, UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 }, EnableRaisingEvents = true };
            child.StartInfo.EnvironmentVariables["PYTHONIOENCODING"] = "utf-8";
            child.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null) Ui(delegate { Protocol(e.Data); }); };
            child.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e) { if (e.Data != null) Append(e.Data); };
            var running = child;
            child.Exited += delegate
            {
                int code;
                try { running.WaitForExit(); code = running.ExitCode; } catch (InvalidOperationException) { return; }
                Ui(delegate { if (child != running) return; if (job != null) { job.Dispose(); job = null; } running.Dispose(); child = null; Busy(false); if (cancelled) status.Text = "Stopped. Click Build APK or Install dependencies to retry."; else if (code != 0) status.Text = failure ?? "Could not finish - see the log."; });
            };
            child.Start(); job.Assign(child);
            // The backend waits for this before it can create any children.
            child.StandardInput.WriteLine("start"); child.StandardInput.Flush();
            child.BeginOutputReadLine(); child.BeginErrorReadLine();
        }
        catch (Exception error)
        {
            if (job != null) { job.Dispose(); job = null; }
            if (child != null) { try { if (!child.HasExited) child.Kill(); } catch (InvalidOperationException) {} child.Dispose(); child = null; }
            Append(error.Message); Busy(false); status.Text = "Could not start the build tools - see log.";
        }
    }

    void Protocol(string line)
    {
        Dictionary<string, object> item;
        try { item = json.Deserialize<Dictionary<string, object>>(line); } catch (ArgumentException) { Append(line); return; }
        if (item == null || !item.ContainsKey("type")) return;
        string type = item["type"] as string;
        if (type == "check")
        {
            ready = (bool)item["ready"];
            var missing = new List<string>();
            foreach (object value in (System.Collections.IEnumerable)item["missing"]) missing.Add(Convert.ToString(value));
            requirements.Text = ready ? "1. Build tools ready\nChoose your disc and build the APK." : "1. Build tools need setup\n" + string.Join(", ", missing.ToArray());
            status.Text = ready ? "Build tools ready." : "Install dependencies to finish setup.";
            Buttons();
        }
        else if (type == "status" || type == "error") { status.Text = (string)item["message"]; if (type == "error") failure = status.Text; Append(status.Text); if (busy && type == "status") { progress.Style = ProgressBarStyle.Marquee; progress.Value = 0; } }
        else if (type == "log") Append((string)item["message"]);
        else if (type == "download")
        {
            long total = Convert.ToInt64(item["total"]), received = Convert.ToInt64(item["received"]);
            if (total > 0) { progress.Style = ProgressBarStyle.Blocks; progress.Value = (int)Math.Min(100, received * 100 / total); }
        }
        else if (type == "built") { apk = (string)item["apk"]; status.Text = "APK ready. Open its folder or install it on your phone."; }
        else if (type == "license")
        {
            bool accept;
            using (var dialog = new Licence((string)item["text"])) accept = dialog.ShowDialog(this) == DialogResult.OK;
            try { child.StandardInput.WriteLine(accept ? "accept" : "decline"); child.StandardInput.Flush(); }
            catch (Exception error) { Append(error.Message); }
        }
    }
    void Cancel() { cancelled = true; var download = activeDownload; if (download != null) download.Abort(); if (job != null) { job.Dispose(); job = null; } }

    public int BootstrapTest() { EnsurePython(); return File.Exists(Python) ? 0 : 1; }

    public int SmokeTest(string folder)
    {
        smoke = true; Directory.CreateDirectory(folder); ShowInTaskbar = false; Opacity = 0; Show(); Application.DoEvents();
        if (build.Enabled || stop.Enabled || reveal.Enabled) return 1;
        using (var initial = new Bitmap(Width, Height)) { DrawToBitmap(initial, new Rectangle(Point.Empty, Size)); initial.Save(Path.Combine(folder, "android-builder-setup.png")); }
        string fake = Path.Combine(folder, "example disc & unicode-\u00e9.iso"); File.WriteAllText(fake, "test"); disc.Text = fake;
        Protocol("{\"type\":\"check\",\"ready\":true,\"missing\":[]}"); if (!build.Enabled) return 2;
        Busy(true); if (build.Enabled || install.Enabled || !stop.Enabled) return 3;
        Busy(false); Protocol("{\"type\":\"check\",\"ready\":false,\"missing\":[\"Java 17\"]}"); if (build.Enabled) return 4;
        Protocol("{\"type\":\"check\",\"ready\":true,\"missing\":[]}");
        using (var image = new Bitmap(Width, Height)) { DrawToBitmap(image, new Rectangle(Point.Empty, Size)); image.Save(Path.Combine(folder, "android-builder.png")); }
        File.Delete(fake); return 0;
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
