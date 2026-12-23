// The settings page. Every change is saved right away, and the tray app picks it up within two seconds.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Shapes;
using Microsoft.Win32;
using Path = System.IO.Path;

public partial class LibraryWindow {
    Process meter;
    bool capturing;                                                // waiting for a new hotkey
    const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";

    static StackPanel Section(StackPanel list, string name) {
        var title = Text(name, "overline");
        title.Margin = new Thickness(0, list.Children.Count == 0 ? 8 : 32, 0, 8);
        list.Children.Add(title);
        var panel = new StackPanel();
        list.Children.Add(new Border { Background = Color("surface-1"), CornerRadius = new CornerRadius(6), Padding = new Thickness(16, 8, 16, 8), Child = panel });
        return panel;
    }
    static void Row(StackPanel section, string name, string note, UIElement control) {
        var row = new DockPanel { MinHeight = 52 };
        var words = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 8, 24, 8) };
        words.Children.Add(Text(name, null, "text"));
        if (note != null) { var n = Text(note, "caption"); n.TextWrapping = TextWrapping.Wrap; n.Margin = new Thickness(0, 2, 0, 0); words.Children.Add(n); }
        DockPanel.SetDock(control, Dock.Right);
        ((FrameworkElement)control).VerticalAlignment = VerticalAlignment.Center;
        System.Windows.Automation.AutomationProperties.SetName(control, name);
        row.Children.Add(control);
        row.Children.Add(words);
        section.Children.Add(row);
    }
    CheckBox Toggle(string key, bool otherwise) {
        var t = new CheckBox { Style = StyleOf("toggle"), IsChecked = Settings.Get(key, otherwise) };
        t.Click += (s, e) => Settings.Set(key, t.IsChecked == true);
        return t;
    }
    UIElement SliderRow(string key, double otherwise, double low, double high, double step, Func<double, string> show) {
        var value = Text("", "caption"); value.Width = 48; value.TextAlignment = TextAlignment.Right; value.VerticalAlignment = VerticalAlignment.Center;
        var slider = new Slider { Width = 200, Minimum = low, Maximum = high, SmallChange = step, LargeChange = step, TickFrequency = step, IsSnapToTickEnabled = true, Value = Settings.Get(key, otherwise) };
        value.Text = show(slider.Value);
        // Save when the slider is let go, so the recorder isn't restarted over and over while it moves.
        var later = new System.Windows.Threading.DispatcherTimer { Interval = TimeSpan.FromMilliseconds(500) };
        later.Tick += (s, e) => { if (Mouse.LeftButton == MouseButtonState.Pressed) return; later.Stop(); Settings.Set(key, slider.Value); };
        slider.ValueChanged += (s, e) => { value.Text = show(slider.Value); later.Stop(); later.Start(); };
        var both = new StackPanel { Orientation = Orientation.Horizontal };
        both.Children.Add(slider); both.Children.Add(value);
        return both;
    }
    static UIElement Segments(IEnumerable<KeyValuePair<string, double>> options, double current, Action<double> chosen) {
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        string group = Guid.NewGuid().ToString();
        foreach (var each in options) {
            var o = each;
            var b = new RadioButton { Content = o.Key, Style = StyleOf("segment"), GroupName = group, IsChecked = Math.Abs(o.Value - current) < 0.5 };
            b.Checked += (s, e) => chosen(o.Value);
            row.Children.Add(b);
        }
        return new Border { Background = Color("surface-2"), CornerRadius = new CornerRadius(4), Padding = new Thickness(2), Child = row };
    }

    void BuildSettings() {
        Settings.Load();
        var list = Find<StackPanel>("SettingsList");
        list.Children.Clear();

        var clips = Section(list, "CLIPS");
        Row(clips, "Clip length", "Longer clips use more memory: about 4 MB a second.", SliderRow("clip_seconds", 30, 10, 120, 5, v => v + " s"));
        Row(clips, "Hotkey", "Press it any time to save the last moments.", HotkeyButton("hotkey", "Alt+F8"));
        Row(clips, "Recording hotkey", "Starts a longer recording, and stops it again. Uses about 4 to 14 GB an hour.", HotkeyButton("record_hotkey", "Alt+F7"));
        var folder = new Button { Style = StyleOf("secondary"), Content = "Change" };
        folder.Click += (s, e) => {
            using (var d = new System.Windows.Forms.FolderBrowserDialog { SelectedPath = Settings.ClipsFolder, Description = "Where should clips be saved?" })
                if (d.ShowDialog() == System.Windows.Forms.DialogResult.OK) { Settings.Set("clips_folder", d.SelectedPath); BuildSettings(); }
        };
        Row(clips, "Folder", Settings.ClipsFolder, folder);

        var recording = Section(list, "RECORDING");
        Row(recording, "Record games automatically", "Starts when a game is in front and stops when it closes.", Toggle("auto_start", true));
        Row(recording, "Start with Windows", null, StartupToggle());
        Row(recording, "Sound after saving", null, Toggle("sound", true));
        Row(recording, "Popup after saving", "Problems are always shown.", Toggle("popup", true));

        var sound = Section(list, "MICROPHONE");
        BuildMic(sound);

        var mix = Section(list, "SOUND BALANCE");
        var about = Text("How loud each part is in the full mix. Every part is also saved on its own track, so you can still change it later.", "caption");
        about.TextWrapping = TextWrapping.Wrap; about.Margin = new Thickness(0, 8, 0, 4);
        mix.Children.Add(about);
        Func<double, string> percent = v => Math.Round(v * 100) + "%";
        Row(mix, "Game", null, SliderRow("volume_game", 1, 0, 3, 0.05, percent));
        Row(mix, "Microphone", null, SliderRow("volume_mic", 1, 0, 3, 0.05, percent));
        Row(mix, "Voice chat", null, SliderRow("volume_voice", 1, 0, 3, 0.05, percent));
        Row(mix, "Everything else", null, SliderRow("volume_other", 1, 0, 3, 0.05, percent));

        var discord = Section(list, "DISCORD");
        Row(discord, "Your plan", "Sets how large a clip can be when you copy it and paste it yourself.", Segments(new Dictionary<string, double> { { "Free, 20 MB", 20 }, { "Basic, 50 MB", 50 }, { "Nitro, 1 GB", 1000 } },
            Settings.Get("discord_limit_mb", 20.0), v => Settings.Set("discord_limit_mb", v)));
        BuildChannel(Section(list, "DISCORD CHANNEL"));

        var always = Settings.List("always_games"); var never = Settings.List("never_games");
        var games = Section(list, "GAMES");
        if (always.Count + never.Count == 0) {
            var none = Text("Games are found automatically. If one is missed, open it, then click the tray icon and choose “Record” and its name.", "caption");
            none.TextWrapping = TextWrapping.Wrap; none.Margin = new Thickness(0, 8, 0, 8);
            games.Children.Add(none);
        }
        Action<List<string>, string, string> show = (names, key, note) => {
            foreach (var each in names) {
                var n = each;
                var remove = new Button { Style = StyleOf("ghost"), Content = Glyph("close"), ToolTip = "Remove" };
                remove.Click += (s, e) => { Settings.Set(key, string.Join("|", Settings.List(key).Where(x => x != n))); BuildSettings(); };
                Row(games, n, note, remove);
            }
        };
        show(always, "always_games", "Always recorded");
        show(never, "never_games", "Never recorded");
        var add = new Button { Style = StyleOf("secondary"), Content = "Choose program" };
        add.Click += (s, e) => {
            var d = new OpenFileDialog { Filter = "Programs|*.exe", Title = "Choose a program that should never be recorded" };
            if (d.ShowDialog(this) == true) { Settings.Set("never_games", string.Join("|", Settings.List("never_games").Concat(new[] { Path.GetFileName(d.FileName) }).Distinct())); BuildSettings(); }
        };
        Row(games, "Never record a program", "For anything wrongly treated as a game.", add);

        bool byHand = File.Exists(Path.Combine(Media.Folder, "portable"));
        var aboutSection = Section(list, "ABOUT");
        Row(aboutSection, "Clipper " + Updates.Current, byHand ? "This copy is updated by hand." : "New versions are checked once a day. When one is ready, Update appears in the tray menu.", new Border());
        var notices = new Button { Style = StyleOf("secondary"), Content = "Open" };
        string noticesFile = Path.Combine(Media.Folder, "licenses", "NOTICES.txt");
        notices.Click += (s, e) => { if (File.Exists(noticesFile)) Process.Start(noticesFile); };
        Row(aboutSection, "Open-source notices", "Clipper includes FFmpeg and mpv, which are free software. Their licenses and where to get their source code.", notices);
    }

    // Sending straight to a channel. The link is pasted from the clipboard, never shown and never written to settings.ini.
    string channelProblem;
    void BuildChannel(StackPanel section) {
        bool ready = Discord.Link != null;
        if (ready != Settings.Get("discord_ready", false)) Settings.Set("discord_ready", ready);       // the tray app looks at this
        var buttons = new StackPanel { Orientation = Orientation.Horizontal };
        Action<string, Action<Button>> add = (text, click) => {
            var b = new Button { Style = StyleOf("secondary"), Content = text, Margin = new Thickness(buttons.Children.Count == 0 ? 0 : 8, 0, 0, 0) };
            b.Click += (s, e) => click(b);
            buttons.Children.Add(b);
        };
        Action<Button, Func<string>> run = async (b, work) => {    // returns what to say afterwards
            b.IsEnabled = false;
            try { channelProblem = await System.Threading.Tasks.Task.Run(work); } catch (Exception x) { channelProblem = x.Message; }
            BuildSettings();
        };
        if (ready) {
            add("Send a test", b => run(b, () => { Discord.Post(Discord.Link, "Clipper is connected to this channel.", null, null, 0, null, System.Threading.CancellationToken.None); return "The test message was sent."; }));
            add("Disconnect", b => { Discord.Link = null; channelProblem = null; BuildSettings(); });
        } else add("Paste link", b => {
            string text = "";
            try { text = Clipboard.GetText().Trim(); } catch { }
            if (!Discord.IsLink(text)) { channelProblem = "That isn't a Discord webhook link. Copy it in Discord first, then click Paste link."; BuildSettings(); return; }
            run(b, () => { string name = Discord.Check(text); Discord.Link = text; return "Connected to the webhook “" + name + "”."; });
        });
        Row(section, ready ? "Connected" : "Send clips straight to a channel", channelProblem ?? (ready ? "Clips are only sent when you choose to."
            : "In Discord, open the channel's settings, then Integrations, Webhooks, New Webhook, Copy Webhook URL. Anyone with that link can post in the channel, so keep it private."), buttons);
        if (!ready) return;
        Row(section, "Send hotkey", "Works for 10 seconds after a clip is saved.", HotkeyButton("send_hotkey", "Alt+D"));
        Row(section, "Server boost level", "Sets how large a sent clip can be. Larger limits look sharper.", Segments(new Dictionary<string, double> { { "0 or 1, 20 MB", 20 }, { "2, 50 MB", 50 }, { "3, 100 MB", 100 } },
            Settings.Get("discord_server_mb", 20.0), v => Settings.Set("discord_server_mb", v)));
        Row(section, "Include your microphone", "For clips sent with the hotkey. In the editor, what you hear is what gets sent.", Toggle("discord_send_mic", true));
        Row(section, "Include voice chat", null, Toggle("discord_send_voice", true));
    }

    static readonly Dictionary<string, string> Hotkeys = new Dictionary<string, string> { { "hotkey", "Alt+F8" }, { "send_hotkey", "Alt+D" }, { "record_hotkey", "Alt+F7" } };
    UIElement HotkeyButton(string setting, string otherwise) {
        var b = new Button { Style = StyleOf("secondary"), Content = Settings.Get(setting, otherwise), MinWidth = 120 };
        Action stop = () => { capturing = false; b.Content = Settings.Get(setting, otherwise); };
        b.Click += (s, e) => { capturing = true; b.Content = "Press new keys"; b.Focus(); };
        b.LostKeyboardFocus += (s, e) => stop();
        b.PreviewKeyDown += (s, e) => {
            if (!capturing) return;
            e.Handled = true;
            Key key = e.Key == Key.System ? e.SystemKey : e.Key;
            if (key == Key.Escape) { stop(); return; }
            string name = HotkeyName(key);
            if (name == null) return;                              // only a modifier so far, or a key that can't be used
            var mods = Keyboard.Modifiers;
            string full = ((mods & ModifierKeys.Control) != 0 ? "Ctrl+" : "") + ((mods & ModifierKeys.Alt) != 0 ? "Alt+" : "") + ((mods & ModifierKeys.Shift) != 0 ? "Shift+" : "") + name;
            // A bare letter or number would fire while typing or playing.
            if (mods == ModifierKeys.None && name.Length == 1) { b.Content = "Add Ctrl, Alt or Shift"; return; }
            if (Hotkeys.Any(h => h.Key != setting && full == Settings.Get(h.Key, h.Value))) { b.Content = "Already used"; return; }
            Settings.Set(setting, full);
            stop();
        };
        return b;
    }
    static string HotkeyName(Key k) {
        if (k >= Key.A && k <= Key.Z) return k.ToString();
        if (k >= Key.D0 && k <= Key.D9) return ((int)(k - Key.D0)).ToString();
        if (k >= Key.F1 && k <= Key.F24) return k.ToString();
        if (k >= Key.NumPad0 && k <= Key.NumPad9) return "Num" + (int)(k - Key.NumPad0);
        switch (k) {
            case Key.Insert: return "Insert"; case Key.Delete: return "Delete"; case Key.Home: return "Home"; case Key.End: return "End";
            case Key.PageUp: return "PageUp"; case Key.PageDown: return "PageDown"; case Key.Pause: return "Pause"; case Key.Scroll: return "ScrollLock";
            case Key.Multiply: return "NumMultiply"; case Key.Add: return "NumPlus"; case Key.Subtract: return "NumMinus";
        }
        return null;
    }

    static UIElement StartupToggle() {
        string command = Media.Quote(Path.Combine(Media.Folder, "agent.exe"));
        var t = new CheckBox { Style = StyleOf("toggle") };
        using (var k = Registry.CurrentUser.OpenSubKey(RunKey)) t.IsChecked = k != null && k.GetValue("Clipper") as string == command;
        t.Click += (s, e) => {
            using (var k = Registry.CurrentUser.CreateSubKey(RunKey)) if (t.IsChecked == true) k.SetValue("Clipper", command); else k.DeleteValue("Clipper", false);
        };
        return t;
    }

    void BuildMic(StackPanel section) {
        var names = new List<string>();
        string standard = "";
        try {
            foreach (var line in Media.Run("recorder.exe", "--list-mics").Split('\n')) {
                var part = line.Trim('\r').Split('\t');
                if (part.Length < 2) continue;
                names.Add(part[0]);
                if (part[1] == "1") standard = part[0];
            }
        } catch { }
        Func<string, string, ComboBox> choose = (key, empty) => {
            var box = new ComboBox { Width = 300 };
            string current = Settings.Get(key, "");
            box.Items.Add(empty);
            foreach (var n in names) box.Items.Add(n);
            if (current != "" && !names.Contains(current)) box.Items.Add(current);
            box.SelectedItem = current == "" ? empty : current;
            box.SelectionChanged += (s, e) => { Settings.Set(key, (string)box.SelectedItem == empty ? "" : (string)box.SelectedItem); if (key == "mic") StartMeter(); };
            return box;
        };
        Row(section, "Microphone", standard == "" ? "No microphone found" : "Windows default: " + standard, choose("mic", "Windows default"));
        Row(section, "If it isn't there", "Used when the first one disappears, such as when a mixer app closes.", choose("mic_fallback", "Windows default"));
        var bar = new Border { Background = Color("success"), CornerRadius = new CornerRadius(3), HorizontalAlignment = HorizontalAlignment.Left, Width = 0, Name = "Level" };
        var track = new Grid { Width = 300, Height = 6 };
        track.Children.Add(new Border { Background = Color("surface-3"), CornerRadius = new CornerRadius(3) });
        track.Children.Add(bar);
        levelBar = bar;
        Row(section, "Level", "Speak to check that it moves.", track);
        StartMeter();
    }

    Border levelBar;
    void StartMeter() {
        StopMeter();
        try {
            meter = Process.Start(new ProcessStartInfo(Path.Combine(Media.Folder, "recorder.exe"), "--meter " + Media.Quote(Settings.Get("mic", ""))) { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true });
            Jobs.EndWithUs(meter);
        } catch { return; }
        var mine = meter;
        double shown = 0;
        mine.OutputDataReceived += (s, e) => {
            int v;
            if (!int.TryParse(e.Data, out v)) return;
            // -60 dB to 0 dB across the bar, falling back smoothly
            double level = v <= 0 ? 0 : Math.Max(0, Math.Min(1, 1 + 20 * Math.Log10(v / 10000.0) / 60));
            shown = Math.Max(level, shown - 0.05);
            Dispatcher.BeginInvoke(new Action(() => { if (meter == mine && levelBar != null) levelBar.Width = 300 * shown; }));
        };
        mine.BeginOutputReadLine();
    }
    void StopMeter() {
        if (meter != null) try { meter.Kill(); } catch { }
        meter = null;
    }
}
