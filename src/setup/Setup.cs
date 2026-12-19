// Clipper-Setup.exe: installs Clipper for this Windows user (no admin), and is what an update runs.
// The same program without the programs inside it is uninstall.exe, which sits in the installed folder.
//   (nothing)          install into %LOCALAPPDATA%\Programs\Clipper, with a Start menu entry and Start with Windows
//   --to <folder>      install somewhere else (tests)
//   --update <folder>  replace the programs in that folder and start Clipper again (the tray app runs this)
//   --uninstall        remove the programs, the Start menu entry and Start with Windows; clips and settings stay
//   --yes              go ahead without waiting for a click (tests)
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using Microsoft.Win32;

public static class Setup {
    // Tests run beside a real copy, so everything they register carries their own name.
    static readonly string Name = "Clipper" + Environment.GetEnvironmentVariable("CLIPPER_TEST_NAME");
    const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run", UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\";
    static string Shortcut { get { return Path.Combine(Environment.GetEnvironmentVariable("APPDATA"), @"Microsoft\Windows\Start Menu\Programs", Name + ".lnk"); } }

    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr h, int what, ref int value, int size);

    [STAThread]
    static int Main(string[] all) {
        bool yes = all.Contains("--yes");
        var args = all.Where(a => a != "--yes").ToArray();
        string mode = args.Length > 0 ? args[0] : Path.GetFileName(Environment.GetCommandLineArgs()[0]).Equals("uninstall.exe", StringComparison.OrdinalIgnoreCase) ? "--uninstall" : "--install";     // double-clicked uninstall.exe uninstalls
        string folder = (args.Length > 1 ? Path.GetFullPath(args[1]) : mode == "--uninstall" ? AppDomain.CurrentDomain.BaseDirectory
                      : Path.Combine(Environment.GetEnvironmentVariable("LOCALAPPDATA"), "Programs", "Clipper")).TrimEnd('\\');
        if (mode == "--to") mode = "--install";
        var app = new Application();
        foreach (var name in new[] { "Lumen.xaml", "Theme.xaml" })
            using (var s = typeof(Setup).Assembly.GetManifestResourceStream(name)) app.Resources.MergedDictionaries.Add((ResourceDictionary)XamlReader.Load(s));
        int result = 1;
        app.Startup += (o, e) => { var w = new Box(mode, folder, yes, code => { result = code; app.Shutdown(); }); w.Show(); };
        app.Run();
        if (removeLater != null)                                 // uninstall.exe is in that folder: it goes once this program has closed
            Process.Start(new ProcessStartInfo("cmd.exe", "/c ping -n 3 127.0.0.1 >nul & del /q \"" + Path.Combine(removeLater, "uninstall.exe") + "\" & rmdir \"" + removeLater + "\"")
                { CreateNoWindow = true, UseShellExecute = false, WorkingDirectory = Path.GetTempPath() });
        return result;
    }

    // The programs carried inside this file, as a zip.
    static Stream Payload() { return typeof(Setup).Assembly.GetManifestResourceStream("Clipper.zip"); }
    public static string Version() {
        using (var p = Payload()) {
            if (p == null) return "";
            using (var zip = new ZipArchive(p)) { var v = zip.GetEntry("version.txt"); if (v == null) return ""; using (var r = new StreamReader(v.Open())) return r.ReadToEnd().Trim(); }
        }
    }

    static bool FromFolder(Process p, string folder) {
        try { return string.Equals(Path.GetDirectoryName(p.MainModule.FileName), folder, StringComparison.OrdinalIgnoreCase); } catch { return false; }
    }
    static void StartClipper(string folder) {
        string agent = Path.Combine(folder, "agent.exe");          // a second copy would only open the first one's menu
        if (File.Exists(agent) && !Process.GetProcessesByName("agent").Any(p => FromFolder(p, folder)))
            Process.Start(new ProcessStartInfo(agent) { UseShellExecute = false, WorkingDirectory = folder });
    }

    // Asks the running tray app (and library windows) from that folder to finish.
    static void StopClipper(string folder) {
        string agent = Path.Combine(folder, "agent.exe");
        if (File.Exists(agent)) using (var p = Process.Start(new ProcessStartInfo(agent, "--quit") { UseShellExecute = false })) p.WaitForExit(40000);
        // The tray app may still be finishing (it lets a save complete first), and so may its recorder: wait for them.
        // A library window is asked to close (it keeps its edits); its players and exports go with it.
        foreach (var name in new[] { "agent", "recorder", "library", "mpv", "ffmpeg", "ffprobe" })
            foreach (var p in Process.GetProcessesByName(name)) {
                if (!FromFolder(p, folder)) continue;
                if (name == "library") p.CloseMainWindow();
                if (p.WaitForExit(name == "agent" || name == "recorder" ? 40000 : 5000)) continue;
                try { p.Kill(); p.WaitForExit(5000); } catch { }
            }
    }

    // Unpacks everything next to the programs first, so a broken file or a full disk changes nothing.
    static string Stage(string folder) {
        string stage = Path.Combine(folder, ".new");
        if (Directory.Exists(stage)) Directory.Delete(stage, true);
        foreach (var old in Directory.GetFiles(folder, "*.replaced", SearchOption.AllDirectories)) try { File.Delete(old); } catch { }     // from an earlier update
        using (var p = Payload()) using (var zip = new ZipArchive(p))
            foreach (var entry in zip.Entries) {
                string to = Path.GetFullPath(Path.Combine(stage, entry.FullName));
                if (!to.StartsWith(stage + "\\", StringComparison.OrdinalIgnoreCase) || entry.FullName.EndsWith("/")) continue;
                Directory.CreateDirectory(Path.GetDirectoryName(to));
                entry.ExtractToFile(to, true);
            }
        return stage;
    }

    // Each program is moved aside and the new one moved in. If any step fails, everything goes back as it was.
    static void Swap(string folder, string stage) {
        var done = new List<string>();
        try {
            foreach (var from in Directory.GetFiles(stage, "*", SearchOption.AllDirectories)) {
                string to = folder + from.Substring(stage.Length);
                Directory.CreateDirectory(Path.GetDirectoryName(to));
                if (File.Exists(to + ".replaced")) File.Delete(to + ".replaced");
                for (int i = 0; ; i++) {                          // a program that just quit can hold its file for a moment
                    try { if (File.Exists(to)) File.Move(to, to + ".replaced"); break; }
                    catch (IOException) { if (i == 50) throw; Thread.Sleep(200); }
                    catch (UnauthorizedAccessException) { if (i == 50) throw; Thread.Sleep(200); }
                }
                done.Add(to);
                for (int i = 0; ; i++) {                          // antivirus often holds a program it has just seen written
                    try { File.Move(from, to); break; }
                    catch (IOException) { if (i == 50) throw; Thread.Sleep(200); }
                    catch (UnauthorizedAccessException) { if (i == 50) throw; Thread.Sleep(200); }
                }
            }
        } catch {
            foreach (var to in Enumerable.Reverse(done))
                try { if (File.Exists(to + ".replaced")) { if (File.Exists(to)) File.Delete(to); File.Move(to + ".replaced", to); } } catch { }
            throw;
        }
        foreach (var to in done) try { File.Delete(to + ".replaced"); } catch { }
    }

    public static void Install(string folder, bool update) {
        Directory.CreateDirectory(folder);
        string agent = Path.Combine(folder, "agent.exe"), stage = Stage(folder);
        try {
            StopClipper(folder);
            Swap(folder, stage);
            if (!update) {
                using (var k = Registry.CurrentUser.CreateSubKey(RunKey)) k.SetValue(Name, "\"" + agent + "\"");      // exactly what Settings' "Start with Windows" looks for
                MakeShortcut(agent);
            }
            if (!update || Registry.CurrentUser.OpenSubKey(UninstallKey + Name) != null)
                using (var k = Registry.CurrentUser.CreateSubKey(UninstallKey + Name)) {
                    k.SetValue("DisplayName", "Clipper");
                    k.SetValue("DisplayVersion", Version());
                    k.SetValue("DisplayIcon", agent);
                    k.SetValue("InstallLocation", folder);
                    k.SetValue("UninstallString", "\"" + Path.Combine(folder, "uninstall.exe") + "\" --uninstall");
                    k.SetValue("EstimatedSize", (int)(new DirectoryInfo(folder).GetFiles().Sum(f => f.Length) / 1024), RegistryValueKind.DWord);
                    k.SetValue("NoModify", 1, RegistryValueKind.DWord);
                    k.SetValue("NoRepair", 1, RegistryValueKind.DWord);
                }
        } finally {
            try { Directory.Delete(stage, true); } catch { }
            StartClipper(folder);                                    // never leave Clipper stopped, new or old
        }
    }

    static void MakeShortcut(string agent) {
        Directory.CreateDirectory(Path.GetDirectoryName(Shortcut));
        var shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell"));
        var link = shell.GetType().InvokeMember("CreateShortcut", BindingFlags.InvokeMethod, null, shell, new object[] { Shortcut });
        Action<string, object> set = (what, value) => link.GetType().InvokeMember(what, BindingFlags.SetProperty, null, link, new[] { value });
        set("TargetPath", agent);
        set("WorkingDirectory", Path.GetDirectoryName(agent));
        set("Description", "Save the last moments of your games");
        link.GetType().InvokeMember("Save", BindingFlags.InvokeMethod, null, link, null);
    }

    static string removeLater;
    // Only Clipper's own programs go. Settings, logs and clips stay, and so does anything else in the folder.
    public static void Uninstall(string folder) {
        if (!File.Exists(Path.Combine(folder, "agent.exe")) || !File.Exists(Path.Combine(folder, "uninstall.exe"))) throw new Exception("Clipper isn't installed in " + folder + ".");
        StopClipper(folder);
        // Another copy (a build folder's uninstall.exe, say) must not take the real install's entries with it.
        bool ours;
        using (var k = Registry.CurrentUser.OpenSubKey(UninstallKey + Name)) ours = k != null && string.Equals(((k.GetValue("InstallLocation") as string) ?? "").TrimEnd('\\'), folder, StringComparison.OrdinalIgnoreCase);
        using (var k = Registry.CurrentUser.OpenSubKey(RunKey, true))
            if (k != null && string.Equals(k.GetValue(Name) as string, "\"" + Path.Combine(folder, "agent.exe") + "\"", StringComparison.OrdinalIgnoreCase)) k.DeleteValue(Name, false);
        if (ours) {
            Registry.CurrentUser.DeleteSubKeyTree(UninstallKey + Name, false);
            if (File.Exists(Shortcut)) File.Delete(Shortcut);
        }
        foreach (var f in new[] { "agent.exe", "recorder.exe", "library.exe", "ffmpeg.exe", "ffprobe.exe", "mpv.exe", "version.txt" }.Select(n => Path.Combine(folder, n))
                          .Concat(Directory.GetFiles(folder, "*.dll")).Concat(Directory.GetFiles(folder, "*.replaced")))
            try { File.Delete(f); } catch { }
        try { Directory.Delete(Path.Combine(folder, "licenses"), true); } catch { }
        removeLater = folder;
    }

    // What the user sees: one small Lumen window.
    class Box : Window {
        readonly TextBlock heading = new TextBlock(), words = new TextBlock();
        readonly Button go = new Button();
        public Box(string mode, string folder, bool yes, Action<int> done) {
            Title = "Clipper"; Width = 440; SizeToContent = SizeToContent.Height; ResizeMode = ResizeMode.NoResize;
            WindowStartupLocation = WindowStartupLocation.CenterScreen;
            Background = Brush("bg"); FontFamily = new FontFamily("Segoe UI Variable Text, Segoe UI");
            UseLayoutRounding = true; TextOptions.SetTextFormattingMode(this, TextFormattingMode.Display);
            heading.Style = (Style)FindResource("title"); heading.Foreground = Brush("text");
            words.Style = (Style)FindResource("caption"); words.TextWrapping = TextWrapping.Wrap; words.Margin = new Thickness(0, 8, 0, 24);
            go.Style = (Style)FindResource("primary"); go.HorizontalAlignment = HorizontalAlignment.Right; go.MinWidth = 120;
            var panel = new StackPanel { Margin = new Thickness(32, 28, 32, 28) };
            panel.Children.Add(heading); panel.Children.Add(words); panel.Children.Add(go);
            Content = panel;
            SourceInitialized += (s, e) => {                    // dark title bar in Lumen's background colour
                var c = ((SolidColorBrush)Brush("bg")).Color; int on = 1, bgr = c.B << 16 | c.G << 8 | c.R;
                var h = new WindowInteropHelper(this).Handle;
                DwmSetWindowAttribute(h, 20, ref on, 4); DwmSetWindowAttribute(h, 35, ref bgr, 4);
            };
            int result = 1;
            Closed += (s, e) => done(result);
            Action<string, string, string> show = (h, w, button) => { heading.Text = h; words.Text = w; go.Content = button; go.IsEnabled = button != null; go.Visibility = button == null ? Visibility.Hidden : Visibility.Visible; };
            Func<Action, string, string, Task> work = async (job, finished, note) => {
                show(heading.Text, note, null);
                try { await Task.Run(job); result = 0; show(finished, WhatNext(mode), "Done"); }
                catch (Exception x) { show("That didn't work", x.Message, "Close"); }
                go.Click += (s, e) => Close();
                if (mode == "--update" && result == 0 || yes) Close();      // an update needs no click
            };
            if (yes) Loaded += (s, e) => go.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.Primitives.ButtonBase.ClickEvent));
            string version = Setup.Version();
            if (mode == "--uninstall") {
                show("Uninstall Clipper?", "Your clips and settings stay where they are.", "Uninstall");
                go.Click += async (s, e) => { if (heading.Text.StartsWith("Uninstall")) await work(() => Uninstall(folder), "Clipper is uninstalled", "Removing…"); };
            } else if (mode == "--update") {
                heading.Text = "Updating Clipper to " + version;
                Loaded += async (s, e) => await work(() => Install(folder, true), "Clipper is updated", "Clipper restarts in a few seconds.");
            } else if (mode == "--install") {
                show("Install Clipper " + version, "Clipper keeps the last moments of your games in memory. Press a key and they're saved as a video. It installs for you only and needs no admin rights.", "Install");
                go.Click += async (s, e) => { if (heading.Text.StartsWith("Install")) await work(() => Install(folder, false), "Clipper is ready", "Installing…"); };
            } else { yes = false; show("Clipper setup", "Unknown option " + mode + ".", "Close"); go.Click += (s, e) => Close(); }
        }
        static string WhatNext(string mode) {
            if (mode == "--uninstall") return "Your clips are still in your clips folder.";
            string hotkey = "Alt+F8";
            try { var line = File.ReadAllLines(Path.Combine(Environment.GetEnvironmentVariable("LOCALAPPDATA"), "Clipper", "settings.ini")).FirstOrDefault(l => l.StartsWith("hotkey=")); if (line != null) hotkey = line.Substring(7); } catch { }
            return "It's running now: its icon is in the tray, near the clock (Windows may hide it under the ^ arrow). Play a game and press " + hotkey + " to save the last 30 seconds. It starts with Windows from now on.";
        }
        static Brush Brush(string name) { return (Brush)Application.Current.Resources[name]; }
    }
}
