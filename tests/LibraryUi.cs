// Opens the real library window on a copy of some clips and works through it from the inside. Nothing touches the mouse,
// the keyboard, the speakers or the clipboard, so it can run while the PC is in use.
// Usage: libraryui.exe <folder with clips> <folder for pictures>     (settings.ini next to it must point at a copy!)
using System;
using System.Collections.Generic;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Interop;

public static class LibraryUi {
    [STAThread] static int Main(string[] args) {
        var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
        app.Resources.MergedDictionaries.Add((ResourceDictionary)Program.Load("Lumen.xaml"));
        app.Resources.MergedDictionaries.Add((ResourceDictionary)Program.Load("Theme.xaml"));
        int result = 1;
        app.DispatcherUnhandledException += (s, e) => { Console.WriteLine("CRASHED " + e.Exception); e.Handled = true; app.Shutdown(); };
        app.Startup += async (s, e) => {
            // On a second monitor when there is one, so a game on the main monitor is left alone. Never wider than that monitor.
            var screen = System.Windows.Forms.Screen.AllScreens.FirstOrDefault(m => !m.Primary) ?? System.Windows.Forms.Screen.PrimaryScreen;
            LibraryWindow.Room = screen.WorkingArea;
            var w = new LibraryWindow { ShowActivated = false, WindowStartupLocation = WindowStartupLocation.Manual, Left = LibraryWindow.Room.X + 10, Top = LibraryWindow.Room.Y + 10 };
            w.Show();
            try { result = await w.Work(args[0], args[1]); } catch (Exception x) { Console.WriteLine("CRASHED " + x); }
            w.Close(); app.Shutdown();
        };
        app.Run();
        return result;
    }
}

public partial class LibraryWindow {
    public static System.Drawing.Rectangle Room;                  // the monitor the test window must stay on
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, int flags);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, int[] r);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
    static int bad;
    static void Ok(string what, bool good, string note = "") { if (!good) bad++; Console.WriteLine((good ? "ok      " : "PROBLEM ") + what + "  " + note); }
    string pictures;
    async Task Picture(string name) {
        await Task.Delay(350);
        var h = new WindowInteropHelper(this).Handle; var r = new int[4]; GetWindowRect(h, r);
        using (var b = new Bitmap(r[2] - r[0], r[3] - r[1])) {
            using (var g = Graphics.FromImage(b)) { var dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
            b.Save(Path.Combine(pictures, name + ".png"));
        }
    }
    bool ScreenPicture(string name) {                             // what is really on screen, video included, unless another window covers it
        var seen = new HashSet<int>();
        var area = Find<Border>("PlayerHost"); var p = area.PointToScreen(new System.Windows.Point(0, 0)); var q = area.PointToScreen(new System.Windows.Point(area.ActualWidth, area.ActualHeight));
        using (var b = new Bitmap((int)(q.X - p.X), (int)(q.Y - p.Y))) {
            using (var g = Graphics.FromImage(b)) g.CopyFromScreen((int)p.X, (int)p.Y, 0, 0, b.Size);
            b.Save(Path.Combine(pictures, name + ".png"));
            for (int x = 0; x < b.Width; x += 37) for (int y = 0; y < b.Height; y += 23) seen.Add(b.GetPixel(x, y).ToArgb());
        }
        var at = WindowFromPoint((int)(p.X + q.X) / 2, (int)(p.Y + q.Y) / 2); int owner; GetWindowThreadProcessId(GetAncestor(at, 2), out owner);
        Console.WriteLine("        on top there: " + (owner == System.Diagnostics.Process.GetCurrentProcess().Id ? "our window" : "another window"));
        return seen.Count > 50;
    }
    [StructLayout(LayoutKind.Sequential)] struct Spot { public int X, Y; }
    [DllImport("user32.dll", EntryPoint = "WindowFromPoint")] static extern IntPtr WindowFromSpot(Spot p);
    static IntPtr WindowFromPoint(int x, int y) { return WindowFromSpot(new Spot { X = x, Y = y }); }
    [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr h, int kind);
    [DllImport("user32.dll")] static extern int GetWindowThreadProcessId(IntPtr h, out int pid);
    static async Task<bool> Until(Func<bool> done, double seconds = 10) { for (int i = 0; i < seconds * 20; i++) { if (done()) return true; await Task.Delay(50); } return false; }
    void Press(string name) { Find<Button>(name).RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent)); }
    void Tap(UIElement on, System.Windows.Input.Key key) {         // only this window sees it
        var source = PresentationSource.FromVisual(this);
        on.RaiseEvent(new System.Windows.Input.KeyEventArgs(System.Windows.Input.Keyboard.PrimaryDevice, source, 0, key) { RoutedEvent = UIElement.PreviewKeyDownEvent });
    }
    string Shown(string name) { return Find<TextBlock>(name).Text; }

    async Task Channel() {                                         // tests/discord.py --window starts the stand-in
        Discord.Link = null; BuildSettings(); ShowSettings(); await Task.Delay(300);
        Ok("only real Discord links are accepted", Discord.IsLink("https://discord.com/api/webhooks/123/ab-c_D") && !Discord.IsLink("https://discord.com.evil.net/api/webhooks/123/abc") && !Discord.IsLink("http://discord.com/api/webhooks/123/abc") && !Discord.IsLink("hello"));
        string link = "https://discord.com/api/webhooks/123456789012345678/test_Token-abc";
        Ok("link is checked", Discord.Check(link) == "Clips");
        Find<StackPanel>("SettingsList").Children[Find<StackPanel>("SettingsList").Children.Count - 1].UpdateLayout();
        await ShowChannelRows("10-channel-off");
        Discord.Link = link; BuildSettings();
        Ok("the tray app is told", Settings.Get("discord_ready", false));
        await ShowChannelRows("11-channel-on");
        var settingsList = Find<StackPanel>("SettingsList");
        ((FrameworkElement)settingsList.Children[settingsList.Children.Count - 1]).BringIntoView(); await Picture("11b-about");
        Ok("the open-source notices are there to open", File.Exists(Path.Combine(Media.Folder, "licenses", "NOTICES.txt")) && settingsList.Children.OfType<TextBlock>().Any(t => t.Text == "ABOUT"));
        Width = MinWidth; OpenClip(clips.First(c => c.Game == "Roblox" && c.Seconds > 25)); ShowDrawer(true);
        await Until(() => info != null && position > 0.3); await Picture("12-send-button");
        MoveStart(10); MoveEnd(18); Export(Goal.Send); await Until(() => Shown("ProgressText") == "Sending", 30); await Picture("13-sending");
        Ok("send from the editor", await Until(() => work == null, 60) && Shown("ResultText").StartsWith("Sent"), Shown("ResultText"));
        OpenClip(clips.First(c => c.Game == "Roblox" && c.Seconds > 25)); await Until(() => info != null);
        MoveStart(10); MoveEnd(18); Export(Goal.Send);             // and leave at once, while it is still being made to fit
        ShowLibrary();
        Ok("leaving the editor keeps sending, and says so", Find<StackPanel>("WorkNote").Visibility == Visibility.Visible && Shown("WorkText").StartsWith("Still working on “Roblox · "), Shown("WorkText"));
        Ok("and the library says when it's sent", await Until(() => work == null, 60) && Shown("WorkText").Contains("Sent to your Discord channel"), Shown("WorkText"));
        await Picture("14-sent-from-library");
        var again = clips.First(c => c.Game == "Roblox" && c.Seconds > 25); OpenClip(again); await Until(() => info != null);
        Export(Goal.Send); ShowLibrary(); OpenClip(again);          // out and straight back in, as a rename does
        Ok("back in the editor, the result shows there and the library note goes", await Until(() => work == null, 60) && Shown("ResultText").StartsWith("Sent")
            && Find<StackPanel>("WorkNote").Visibility == Visibility.Collapsed, Shown("ResultText"));
        ShowLibrary();
        Discord.Link = null; BuildSettings();
    }
    async Task ShowChannelRows(string name) {
        var list = Find<StackPanel>("SettingsList");
        var title = list.Children.OfType<TextBlock>().First(t => t.Text == "DISCORD CHANNEL");
        ((FrameworkElement)list.Children[list.Children.IndexOf(title) + 1]).BringIntoView(); await Picture(name);
    }

    public async Task<int> Work(string folder, string pictureFolder) {
        if (!folder.StartsWith(@"C:\Dev\build\", StringComparison.OrdinalIgnoreCase)) { Console.WriteLine("the clips folder must be under C:\\Dev\\build (this test renames and deletes clips), stopping"); return 1; }
        Silent = true; pictures = pictureFolder; Directory.CreateDirectory(pictures);
        if (!Settings.ClipsFolder.Equals(folder, StringComparison.OrdinalIgnoreCase)) { Console.WriteLine("settings.ini points somewhere else, stopping"); return 1; }
        await Until(() => clips.Count > 0 && clips.All(c => c.Thumb != null), 20);
        int all = clips.Count;
        Ok("every clip listed, by day", Find<ListBox>("Grid").Items.Count > 0 && Shown("Count") == all.ToString(), all + " clips");
        await Picture("1-library");
        Find<ComboBox>("Filter").SelectedItem = "Minecraft"; await Task.Delay(100);
        Ok("filter by game", Shown("Count") == clips.Count(c => c.Game == "Minecraft").ToString() && Shown("ListTitle") == "Minecraft");
        Find<ComboBox>("Filter").SelectedIndex = 0;
        foreach (int i in new[] { 1, 2, 0 }) { Find<ComboBox>("Sort").SelectedIndex = i; await Task.Delay(50); }
        Find<TextBox>("Search").Text = "roblox today"; await Task.Delay(100);
        Ok("search matches every word", Shown("Count") == clips.Count(c => c.Game == "Roblox" && c.Day == "Today").ToString(), Shown("Count"));
        Find<TextBox>("Search").Text = "nothing like this"; await Task.Delay(100);
        Ok("empty message", Find<StackPanel>("Empty").Visibility == Visibility.Visible);
        Find<TextBox>("Search").Text = "";
        // A clips folder on a drive that isn't there says so, instead of "No clips yet".
        string realFolder = Settings.Get("clips_folder", ""), missing = "ABCDEFGHIJKLMNOPQRSTUVWXYZ".Select(l => l + @":\").First(d => !Directory.Exists(d)) + "Clips";
        Settings.Set("clips_folder", missing); Reload();
        Ok("a missing drive is named", await Until(() => clips.Count == 0 && Find<TextBlock>("EmptyTitle").Text == "Clips folder not found" && Find<TextBlock>("EmptyText").Text.Contains(missing)), Find<TextBlock>("EmptyTitle").Text);
        Settings.Set("clips_folder", realFolder); Reload();
        await Until(() => clips.Count == all);

        // Half-made files from a save that was stopped are swept; one that is being written right now is left.
        string leftOld = Path.Combine(realFolder, "Roblox", "left behind (edited).mp4.partial"), leftNew = Path.Combine(realFolder, "Roblox", "in progress.mp4.partial");
        File.WriteAllText(leftOld, "x"); File.SetLastWriteTime(leftOld, DateTime.Now.AddHours(-1)); File.WriteAllText(leftNew, "x");
        ClipStore.SweepUnfinished(realFolder);
        Ok("a stopped save's leftover is swept, a running one isn't", !File.Exists(leftOld) && File.Exists(leftNew));
        File.Delete(leftNew);

        // A long recording is marked, with hours in its length; one cut off by a crash is kept; one still being written is left alone.
        var longOne = new Clip { Name = "Roblox recording 2026-12-23 14-03-11", Game = "Roblox", Time = DateTime.Now };
        Ok("a recording is marked and isn't seen as renamed", longOne.Recording && !longOne.Named && longOne.About.StartsWith("Recording · ") && !new Clip { Name = "Roblox 2026-12-23 14-03-11" }.Recording);
        Ok("lengths over an hour show hours", Clock(3725) == "1:02:05" && Clock(3599) == "59:59" && Clock(65.4, true) == "1:05.4", Clock(3725));
        string cut = Path.Combine(realFolder, "Roblox", "Roblox recording 2026-01-01 10-00-00.mp4"), busy = Path.Combine(realFolder, "Roblox", "Roblox recording 2026-01-01 11-00-00.mp4");
        File.WriteAllBytes(cut + ".recording", new byte[20000]);
        using (var writing = new FileStream(busy + ".recording", FileMode.Create, FileAccess.Write, FileShare.ReadWrite)) {
            writing.Write(new byte[20000], 0, 20000); writing.Flush();
            ClipStore.SweepUnfinished(realFolder);
            Ok("a recording cut off by a crash is kept, one being written is left", File.Exists(cut) && !File.Exists(cut + ".recording") && File.Exists(busy + ".recording") && !File.Exists(busy));
        }
        File.Delete(cut); File.Delete(busy + ".recording");

        Ok("versions compare number by number", Updates.Newer("1.10.0", "1.9.2") && Updates.Newer("v2", "1.9.9") && !Updates.Newer("1.0", "1.0.0") && !Updates.Newer("1.0.0", "1.0.1") && Updates.Newer("1.0.0.1", "1.0.0"));
        // A clip ffmpeg can't make a picture of is tried once, and leaves no half-made file behind.
        string junkFolder = Path.Combine(Path.GetTempPath(), "clipper-junk-" + Guid.NewGuid().ToString("N").Substring(0, 6));
        Directory.CreateDirectory(junkFolder); File.WriteAllText(Path.Combine(junkFolder, "Broken 2026-12-01 10-00-00.mp4"), "this is not a video");
        var junk = ClipStore.Scan(junkFolder).Single();
        bool threw = false; try { ClipStore.MakeThumb(junk); } catch (Exception) { threw = true; }
        var again = System.Diagnostics.Stopwatch.StartNew(); ClipStore.MakeThumb(junk); again.Stop();
        Ok("a clip with no picture is tried once, not on every redraw", threw && junk.Thumb == null && again.ElapsedMilliseconds < 50 && !Directory.GetFiles(Path.Combine(Data.Folder, "thumbs"), "*.tmp.jpg").Any(), again.ElapsedMilliseconds + " ms");
        Directory.Delete(junkFolder, true);

        var first = clips.First(c => c.Game == "Roblox"); var second = clips.First(c => c.Game == "Minecraft");
        OpenClip(first);
        Ok("clip opens and plays", await Until(() => info != null && position > 0.3));
        Ok("a waveform for each sound", await Until(() => waves.Count == info.Parts.Count() && waves.All(v => v.Peaks != null && v.Peaks.Length > info.Duration * 49)), waves.Count + " rows");
        await Picture("2-editor");

        double length = info.Duration;
        MoveStart(length * 0.25); MoveEnd(length * 0.75); LoopRange(); await Task.Delay(700);
        Ok("trim shows the new length", Shown("LengthText") == Clock(to - from, true) && Math.Abs(to - from - length / 2) < 0.05, Shown("LengthText") + " " + Shown("LengthNote"));
        var micPop = ((DockPanel)((Border)Find<StackPanel>("Mixer").Children[1]).Child).Children.OfType<Popup>().First();
        ((StackPanel)((Border)micPop.Child).Child).Children.OfType<Button>().First().RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        Ok("mute", waves[1].Track.Muted && waves[1].Track.Level == 0);
        await Picture("3-trimmed");
        var button = ((DockPanel)((Border)Find<StackPanel>("Mixer").Children[0]).Child).Children.OfType<Button>().First();
        var pop = ((DockPanel)((Border)Find<StackPanel>("Mixer").Children[0]).Child).Children.OfType<Popup>().First();
        string closedBy = "nothing";
        pop.Closed += (x, y) => closedBy = "active window " + GetForegroundWindow() + ", mouse " + (GetAsyncKeyState(1) != 0 ? "pressed" : "not pressed") + "\n" + Environment.StackTrace;
        button.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent)); await Task.Delay(300);
        var slider = ((StackPanel)((Border)pop.Child).Child).Children.OfType<Slider>().First();
        slider.Value = 1.5;
        pop.Child.UpdateLayout(); await Task.Delay(100);
        Ok("volume popup", pop.IsOpen && waves[0].Track.Volume == 1.5 && ((Border)pop.Child).ActualWidth > 200, "open " + pop.IsOpen + ", closed by " + closedBy + ", volume " + waves[0].Track.Volume + ", width " + ((Border)pop.Child).ActualWidth);
        var render = new System.Windows.Media.Imaging.RenderTargetBitmap((int)pop.Child.RenderSize.Width, (int)pop.Child.RenderSize.Height, 96, 96, System.Windows.Media.PixelFormats.Pbgra32);
        render.Render(pop.Child); var png = new System.Windows.Media.Imaging.PngBitmapEncoder(); png.Frames.Add(System.Windows.Media.Imaging.BitmapFrame.Create(render));
        using (var f = File.Create(Path.Combine(pictures, "4-volume.png"))) png.Save(f);
        pop.IsOpen = false;

        // Crop: a still frame with a box. Drag a side, a corner and the middle the same way the mouse would.
        StartCrop();
        Ok("crop shows a still frame in place of the video", await Until(() => stillsShown > 0) && Find<Border>("PlayerHost").Visibility == Visibility.Hidden && Find<Canvas>("CropLayer").Visibility == Visibility.Visible);
        await Picture("3b-crop-whole");
        Action<string, double, double> drag = (grip, dx, dy) => { startX = boxX; startY = boxY; startW = boxW; startH = boxH; DragGrip(grip, dx, dy); };
        drag("right", -info.Width / 4.0, 0);
        Ok("dragging a side", boxX == 0 && Math.Abs(boxW - info.Width * 0.75) < 1 && boxH == info.Height, boxW + " wide");
        drag("top-left", 200, 100);
        Ok("dragging a corner", boxX == 200 && boxY == 100 && Math.Abs(boxW - (info.Width * 0.75 - 200)) < 1 && boxH == info.Height - 100);
        double kept = boxW;
        drag("move", -5000, 9000);
        Ok("moving stays inside the picture", boxX == 0 && boxY == 100 && boxW == kept);
        drag("left", 5000, 0);
        Ok("a side can't pass the other side", boxW == Crop.Smallest);
        DrawBox(info.Width - 10, info.Height - 10, info.Width - 700, info.Height - 700);
        Ok("drawing a new box, from any corner", boxX == info.Width - 700 && boxY == info.Height - 700 && boxW == 690 && boxH == 690, boxX + "," + boxY + " " + boxW + "x" + boxH);
        DrawBox(30, 30, 0, 0);
        Ok("a tiny box drawn toward the picture's corner stays inside it", boxX == 0 && boxY == 0 && boxW == Crop.Smallest && boxH == Crop.Smallest, boxX + "," + boxY + " " + boxW + "x" + boxH);
        DrawBox(info.Width - 10, info.Height - 10, info.Width - 700, info.Height - 700);
        FitPicture();
        Ok("the corner handle sits on the box's corner", Math.Abs(Canvas.GetLeft(grips["bottom-right"]) + Grip / 2 - (pictureX + (boxX + boxW) * pictureScale)) < 1);
        int stills = stillsShown; SeekTo(position + 2);
        Ok("moving in time shows that moment", await Until(() => stillsShown > stills));
        Tap(Find<Canvas>("CropLayer"), System.Windows.Input.Key.Escape);
        Ok("Esc puts the crop back as it was", !cropping && crop == null && Find<Border>("PlayerHost").Visibility == Visibility.Visible && Shown("CropText") == "Crop");
        Press("Crop"); await Until(() => stillsShown > stills + 1);
        Ok("the clip is still open for cropping", info != null && open != null && cropping, "info " + (info != null) + ", open " + (open == null ? "none" : open.Name) + ", cropping " + cropping + ", page " + (Find<FrameworkElement>("EditorPage").Visibility));
        drag("left", info.Width / 2.0 - info.Height / 2.0, 0); drag("right", -(info.Width / 2.0 - info.Height / 2.0), 0);
        await Picture("3c-crop-square");
        Press("CropDone");
        var square = crop;
        Ok("Done keeps the crop", !cropping && square != null && square.Width == square.Height && Shown("CropText") == square.ToString() && Find<Border>("PlayerHost").Visibility == Visibility.Visible, Shown("CropText"));
        await Task.Delay(500); await Picture("3d-cropped");

        // Shape: the player takes the phone's shape, and the choice is part of the clip's edits.
        var shape = Find<ComboBox>("Shape"); var video = (FrameworkElement)Find<Border>("PlayerHost").Child;
        double wideBefore = video.ActualWidth;
        shape.SelectedIndex = 1; await Task.Delay(800);
        Ok("a phone shape shows in the player", Math.Abs(video.ActualWidth * 16 / 9 - video.ActualHeight) < 2 && video.ActualHeight > Find<Border>("PlayerHost").ActualHeight - 2, video.ActualWidth + "x" + video.ActualHeight);
        ScreenPicture("3e-phone-player"); await Picture("3e-phone");
        Ok("the shape is remembered with the crop", EditStore.Get(first.Path).Frame == "9:16" && EditStore.Get(first.Path).Crop.Width == square.Width);
        var framed = first.Edits.Look;
        shape.SelectedIndex = 0; await Task.Delay(700);
        Ok("the original shape comes back", video.ActualWidth == wideBefore && EditStore.Get(first.Path).Frame == null && first.Edits.Look != framed);
        shape.SelectedIndex = 1; await Task.Delay(700);

        Press("OpenDrawer"); await Task.Delay(200);
        Ok("clip list slides in", DrawerOpen && Shown("DrawerCount") == all.ToString() && ((Clip)Find<ListBox>("DrawerList").SelectedItem).Path == first.Path);
        await Picture("5-drawer");
        Press("SaveCopy");                                         // keeps saving while another clip is opened
        Find<TextBox>("DrawerSearch").Text = "mine"; await Task.Delay(100);
        Ok("search inside the editor", Find<ListBox>("DrawerList").Items.Cast<Clip>().All(c => c.Game == "Minecraft") && Find<ListBox>("DrawerList").Items.Count > 0 && open == first);
        await Picture("5b-drawer-phone");
        var running = player;
        Find<ListBox>("DrawerList").SelectedItem = Find<ListBox>("DrawerList").Items.Cast<Clip>().First(c => c.Path == second.Path);
        Ok("picking a clip switches to it", await Until(() => open != null && open.Path == second.Path && info != null && position > 0.2) && player == running && from == 0 && DrawerOpen && crop == null && Shown("CropText") == "Crop" && frame == null && shape.SelectedIndex == 0 && video.ActualWidth > video.ActualHeight);
        Ok("the save finished anyway", await Until(() => work == null, 30) && Shown("ResultText").Contains(": Saved as"), Shown("ResultText"));      // another clip is open, so the message names the one it is about
        string edited = Path.Combine(Path.GetDirectoryName(first.Path), first.Name + " (edited).mp4");
        var made = File.Exists(edited) ? Media.Read(edited) : null;
        Ok("edited copy is right", made != null && Math.Abs(made.Duration - length / 2) < 0.1 && made.Tracks.Count == 5, made == null ? "missing" : made.Duration + " s");
        Ok("edited copy is phone-shaped", made != null && made.Width == 1080 && made.Height == 1920, made == null ? "missing" : made.Width + "x" + made.Height);
        await Picture("6-switched");
        Ok("new clip shows up in the list", await Until(() => clips.Count == all + 1, 5));

        Export(Goal.Copy);
        Ok("copy for Discord", await Until(() => work == null, 30) && Shown("ResultText").StartsWith("Copied"), Shown("ResultText"));
        Find<TextBox>("DrawerSearch").Text = "";
        Tap(Find<TextBox>("DrawerSearch"), System.Windows.Input.Key.Escape);
        Ok("Esc hides the list but stays on the clip", !DrawerOpen && open.Path == second.Path);

        // Edits are remembered: the first clip was trimmed and cropped, and comes back that way.
        var remembered = EditStore.Get(first.Path);
        Ok("the trim and crop were remembered", remembered != null && remembered.Start > 0.1 && remembered.Crop != null && remembered.Crop.Width == square.Width && first.Edits == remembered && first.Length < first.Seconds - 1,
            remembered == null ? "nothing" : remembered.Start + "-" + remembered.End + " " + remembered.Crop);
        Ok("the untouched clip has no edits", EditStore.Get(second.Path) == null && second.Edits == null);
        OpenClip(first);
        Ok("reopening a clip brings its edits back", await Until(() => open == first && info != null && Math.Abs(from - remembered.Start) < 0.05 && Math.Abs(to - remembered.End) < 0.05 && crop != null && crop.Width == square.Width && frame != null && shape.SelectedIndex == 1, 10)
            && Find<Button>("UndoEdits").Visibility == Visibility.Visible, from + "-" + to + " " + crop);
        Ok("and it plays from the trimmed start", await Until(() => position >= remembered.Start - 0.1, 5), position.ToString());
        info.Parts.First().Volume = 0.5; EditsChanged(); await Task.Delay(800);
        Ok("a volume change is remembered too", EditStore.Get(first.Path) != null && EditStore.Get(first.Path).Volume.ContainsKey(info.Parts.First().Title));
        EditStore.Set(first.Path, null); first.Edits = null; first.Thumb = null; OpenClip(first);
        Ok("undoing edits gives the whole clip back", await Until(() => open == first && info != null && from == 0 && Math.Abs(to - info.Duration) < 0.01 && crop == null && frame == null && info.Parts.First().Volume == 1, 10)
            && Find<Button>("UndoEdits").Visibility != Visibility.Visible);
        OpenClip(second); await Until(() => open == second && info != null, 10);
        Press("OpenDrawer"); Find<TextBox>("DrawerSearch").Text = "506k edited"; await Task.Delay(100);
        Tap(Find<TextBox>("DrawerSearch"), System.Windows.Input.Key.Enter);
        Ok("Enter opens the first match", await Until(() => open.Name == "506K drop (edited)" && info != null && position > 0.1));
        Find<TextBox>("DrawerSearch").Text = "";
        OpenClip(clips.First(c => c.Path == second.Path)); await Until(() => info != null);
        StartRename(); Find<TextBox>("NameBox").Text = "best run"; EndRename(true);
        Ok("rename", await Until(() => open != null && open.Name == "best run" && info != null) && File.Exists(open.Path) && DrawerClips().Any(c => c.Path == open.Path));
        string starred = open.Path;
        ClipStore.SetFavorite(open, true);
        using (File.Open(starred, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) { StartRename(); Find<TextBox>("NameBox").Text = "locked run"; EndRename(true); }
        Ok("a failed rename keeps the star", await Until(() => open != null && info != null) && open.Path == starred && open.Favorite
            && File.ReadAllLines(Path.Combine(Data.Folder, "favorites.txt")).Contains(starred) && Find<DockPanel>("Result").Visibility == Visibility.Visible, Shown("ResultText"));
        ClipStore.SetFavorite(open, false);
        string gone = open.Path;
        using (File.Open(gone, FileMode.Open, FileAccess.Read, FileShare.ReadWrite)) DeleteNow();
        Ok("a clip in use elsewhere is kept, with a message", File.Exists(gone) && open.Path == gone && Shown("ResultText").StartsWith("Not deleted"), Shown("ResultText"));
        DeleteNow();                                               // straight away, while the clip is still being read
        Ok("delete moves on to the next clip", !File.Exists(gone) && open != null && open.Path != gone && await Until(() => info != null));
        string saving = open.Path; Export(Goal.Save); bool started = work != null;
        DeleteNow();
        Ok("a clip that is being saved isn't deleted, and the message says why", started && File.Exists(saving) && Shown("ResultText").Contains("being saved"), Shown("ResultText"));
        if (work != null) work.Cancel();
        await Until(() => work == null);
        // A player that dies (a graphics driver reset, say) is noticed and the next clip gets a new one.
        string ourMpv = Path.Combine(Media.Folder, "mpv.exe");
        foreach (var m in System.Diagnostics.Process.GetProcessesByName("mpv")) { try { if (string.Equals(m.MainModule.FileName, ourMpv, StringComparison.OrdinalIgnoreCase)) m.Kill(); } catch { } }
        Ok("a player that dies is noticed", await Until(() => player == null && Shown("ResultText").StartsWith("The player stopped")), Shown("ResultText"));
        OpenClip(clips.First(c => c.Path != open.Path));
        Ok("and the next clip gets a new player", await Until(() => player != null && info != null && position > 0.2));
        Width = MinWidth; Height = MinHeight; await Task.Delay(300); await Picture("7-small");
        Width = Math.Min(1900, Room.Width - 20); Height = Math.Min(960, Room.Height - 20); ShowDrawer(false); await Task.Delay(300); await Picture("8-large"); await Task.Delay(1500); await Picture("8b-large-later");
        bool shows = ScreenPicture("8c-large-screen");
        if (!shows) { await Task.Delay(500); shows = ScreenPicture("8c-large-screen"); }      // the test game's clip flashes all white for 0.1 s every 2 s
        Ok("the picture shows after quick switching", shows);
        Width = Math.Min(1280, Room.Width - 20); Height = Math.Min(860, Room.Height - 20); ShowLibrary(); await Task.Delay(800); await Picture("9-library");
        Ok("player closed", player == null);
        if (Environment.GetEnvironmentVariable("CLIPPER_TEST_DISCORD") != null) await Channel();
        Console.WriteLine(bad == 0 ? "ALL OK" : bad + " PROBLEMS");
        return bad;
    }
}
