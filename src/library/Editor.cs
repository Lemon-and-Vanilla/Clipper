// The editor page: play, trim, mix, export. The original clip is never changed.
using System;
using System.Collections.Generic;
using System.Collections.Specialized;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;
using Path = System.IO.Path;

public partial class LibraryWindow {
    Clip open;
    MediaInfo info;
    double from, to, position;
    bool playing;
    Mpv player;
    string workName;                                               // the clip a save or send is working on
    Clip workClip;
    CancellationTokenSource work, reading = new CancellationTokenSource();
    readonly DispatcherTimer remix = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(60) };
    // Edits are remembered on their own, a moment after the last change, so dragging doesn't write the file every frame.
    readonly DispatcherTimer rememberLater = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(500) };

    void SetUpEditor() {
        Find<Button>("Back").Click += (s, e) => ShowLibrary();
        Find<Button>("Reveal").Click += (s, e) => Process.Start("explorer.exe", "/select," + Media.Quote(open.Path));
        Find<Button>("Star").Click += (s, e) => { ClipStore.SetFavorite(open, !open.Favorite); PaintStar(); };
        Find<Button>("Delete").Click += (s, e) => DeleteClip();
        Find<Button>("Rename").Click += (s, e) => StartRename();
        var box = Find<TextBox>("NameBox");
        box.LostKeyboardFocus += (s, e) => EndRename(true);
        box.KeyDown += (s, e) => { if (e.Key == Key.Enter) EndRename(true); else if (e.Key == Key.Escape) EndRename(false); else return; e.Handled = true; };
        Find<Button>("Play").Click += (s, e) => TogglePlay();
        Find<Button>("CopyDiscord").Click += (s, e) => Export(Goal.Copy);
        Find<Button>("SaveCopy").Click += (s, e) => Export(Goal.Save);
        Find<Button>("SendDiscord").Click += (s, e) => Export(Goal.Send);
        Find<Button>("Cancel").Click += (s, e) => { if (work != null) work.Cancel(); };
        SetUpCrop();
        rememberLater.Tick += (s, e) => RememberEdits();
        Find<Button>("UndoEdits").Click += (s, e) => UndoEdits();
        remix.Tick += (s, e) => { remix.Stop(); if (player != null && info != null) player.Set("lavfi-complex", Mpv.Mix(info) ?? ""); };

        var trim = Find<Canvas>("Trim");
        trim.SizeChanged += (s, e) => { PaintRuler(); PaintTrim(); };
        SetUpDrawer();
        trim.MouseLeftButtonDown += (s, e) => { if (info == null) return; trim.CaptureMouse(); SeekTo(TimeAt(e.GetPosition(trim).X)); };
        trim.MouseMove += (s, e) => { if (trim.IsMouseCaptured) SeekTo(TimeAt(e.GetPosition(trim).X)); };
        trim.MouseLeftButtonUp += (s, e) => trim.ReleaseMouseCapture();
        Find<Thumb>("TrimStart").DragDelta += (s, e) => MoveStart(TimeAt(Mouse.GetPosition(trim).X));
        Find<Thumb>("TrimEnd").DragDelta += (s, e) => MoveEnd(TimeAt(Mouse.GetPosition(trim).X));
        Find<Thumb>("TrimStart").DragCompleted += (s, e) => LoopRange();
        Find<Thumb>("TrimEnd").DragCompleted += (s, e) => { LoopRange(); SeekTo(Math.Max(from, to - 1.5)); };
    }

    public void OpenClip(Clip clip) {
        if (rememberLater.IsEnabled) RememberEdits();              // the clip being left keeps its last change
        reading.Cancel(); reading = new CancellationTokenSource();
        open = clip;
        info = null;
        from = to = position = 0;
        waves.Clear();
        ResetCrop();
        ShowPage("EditorPage");
        PaintName();
        Title = "Clipper: " + Find<TextBlock>("ClipName").Text;
        PaintStar();
        if (work == null) { ShowResult(null, null); Find<StackPanel>("WorkNote").Visibility = Visibility.Collapsed; }
        Find<Button>("UndoEdits").Visibility = Visibility.Collapsed;
        Find<StackPanel>("Mixer").Children.Clear();
        Find<Canvas>("Waves").Children.Clear();
        Find<Canvas>("Ruler").Children.Clear();
        foreach (var t in new[] { "LengthText", "LengthNote", "DiscordNote", "Position" }) Find<TextBlock>(t).Text = "";
        Find<Button>("CopyDiscord").IsEnabled = Find<Button>("SendDiscord").IsEnabled = Find<Button>("SaveCopy").IsEnabled = Find<Button>("Crop").IsEnabled = Find<ComboBox>("Shape").IsEnabled = false;
        Find<Button>("SendDiscord").Visibility = Settings.Get("discord_ready", false) ? Visibility.Visible : Visibility.Collapsed;
        SelectInDrawer();

        var host = Find<Border>("PlayerHost").Child as VideoHost;
        if (host != null && player != null) { ReadClip(clip); return; }     // the player is already running: just change the file
        host = new VideoHost();
        Find<Border>("PlayerHost").Child = host;
        Dispatcher.BeginInvoke(new Action(() => {                  // after layout, when the video area exists
            if (Find<Border>("PlayerHost").Child != host) return;  // another clip was opened meanwhile, with its own video area
            if (open == null || player != null || host.Handle == IntPtr.Zero) return;
            Mpv started;
            try { started = player = new Mpv(host.Handle); } catch (Exception) { ShowResult("danger", "The player couldn't start. mpv.exe is missing from the app folder."); return; }
            player.Changed += (name, value) => Dispatcher.BeginInvoke(new Action(() => {
                if (name != "exited") { PlayerChanged(name, value); return; }
                if (player != started) return;                      // closed with the editor, as it should
                player.Dispose(); player = null;                    // it died (a graphics driver reset, say): the next clip starts a new one
                ShowResult("danger", "The player stopped. Open the clip again to play it.");
            }));
            player.Observe("time-pos");
            player.Observe("pause");
            if (Silent) player.Set("mute", true);
            ReadClip(open);
        }), DispatcherPriority.Loaded);
    }

    void ReadClip(Clip clip) {
        var ui = TaskScheduler.FromCurrentSynchronizationContext();
        var stop = reading.Token;
        Task.Run(() => Media.Read(clip.Path)).ContinueWith(t => {
            if (open != clip || player == null) return;
            if (t.IsFaulted) { ShowResult("danger", "This clip can't be opened: " + t.Exception.InnerException.Message); return; }
            info = t.Result;
            to = info.Duration;
            var saved = clip.Edits = EditStore.Get(clip.Path);     // pick up where this clip was left (fresh: a rescan makes new Clip objects)
            if (saved != null) {
                var edit = saved.ToEdit(info);
                from = edit.Start; to = edit.End; crop = edit.Crop; frame = edit.Frame;
                saved.ApplySound(info.Parts);
            }
            position = from;
            player.Load(clip.Path, Mpv.Mix(info), from);
            LoopRange();
            BuildTracks();
            PaintRuler();
            PaintTrim();
            Find<Button>("CopyDiscord").IsEnabled = Find<Button>("SendDiscord").IsEnabled = Find<Button>("SaveCopy").IsEnabled = work == null;
            Find<Button>("Crop").IsEnabled = Find<ComboBox>("Shape").IsEnabled = true;
            ShowCrop();
            PaintEdited();                                            // the player keeps its crop setting from the clip before
            foreach (var each in waves) {
                var wave = each;
                Task.Run(() => Media.Peaks(clip.Path, wave.Track.Index, stop)).ContinueWith(p => { if (p.Status == TaskStatus.RanToCompletion) { wave.Peaks = p.Result; wave.InvalidateVisual(); } }, ui);
            }
        }, ui);
    }

    void CloseEditor() {
        if (rememberLater.IsEnabled) RememberEdits();
        if (work != null) ShowWorkNote("text-subtle", "Still working on “" + workName + "”…");    // a save or send carries on in the background
        ResetCrop();
        reading.Cancel();
        if (player != null) player.Dispose();
        player = null;
        open = null;
        info = null;
        var area = Find<Border>("PlayerHost").Child as VideoHost;
        Find<Border>("PlayerHost").Child = null;
        if (area != null) area.Dispose();
    }

    void PlayerChanged(string name, object value) {
        if (name == "time-pos" && value != null) { position = Convert.ToDouble(value); PaintPlayhead(); CropFollowTime(); }   // the still catches up once the pause lands
        else if (name == "pause") {
            playing = !(value is bool && (bool)value);
            Find<System.Windows.Shapes.Path>("PlayIcon").Data = (Geometry)Application.Current.Resources[playing ? "i-pause" : "i-play"];
        }
    }

    void TogglePlay() { EndCrop(true); if (player != null) player.Command("cycle", "pause"); }
    void SeekTo(double t) {
        if (info == null || player == null) return;
        position = Math.Max(0, Math.Min(info.Duration - 0.02, t));
        player.Seek(position, true);
        PaintPlayhead();
        CropFollowTime();
    }
    void LoopRange() {                                             // playback repeats the kept part
        if (player == null || info == null) return;
        bool all = from <= 0.01 && to >= info.Duration - 0.01;
        player.Set("ab-loop-a", all ? (object)"no" : from);
        player.Set("ab-loop-b", all ? (object)"no" : to);
    }

    const double Shortest = 0.5;
    void MoveStart(double t) { if (info == null) return; from = Math.Max(0, Math.Min(to - Shortest, t)); SeekTo(from); PaintTrim(); EditsChanged(); }
    void MoveEnd(double t) { if (info == null) return; to = Math.Min(info.Duration, Math.Max(from + Shortest, t)); SeekTo(to - 0.02); PaintTrim(); EditsChanged(); }

    void EditsChanged() { if (info != null && open != null) { rememberLater.Stop(); rememberLater.Start(); } }
    void RememberEdits() {
        rememberLater.Stop();
        if (open == null || info == null) return;
        var edits = ClipEdits.Of(from, to, info.Duration, crop, frame, info.Parts);
        string lookBefore = open.Edits == null ? null : open.Edits.Look;
        try { EditStore.Set(open.Path, edits); } catch (Exception e) { ShowResult("danger", "Your edit couldn't be remembered: " + e.Message); return; }
        lock (open) {                                          // the same lock the picture maker holds
            open.Edits = edits;
            if ((edits == null ? null : edits.Look) != lookBefore) open.Thumb = null;  // its picture is made again when next shown
        }
        PaintEdited();
    }
    void PaintEdited() { Find<Button>("UndoEdits").Visibility = open != null && open.Edits != null ? Visibility.Visible : Visibility.Collapsed; }
    void UndoEdits() {
        if (open == null || !Confirm("Undo all edits?", "The trim, crop, shape and sound go back to how the clip was recorded.", "Undo edits")) return;
        rememberLater.Stop();
        var clip = open;
        try { EditStore.Set(clip.Path, null); } catch (Exception e) { ShowResult("danger", "That didn't work: " + e.Message); return; }
        clip.Edits = null; clip.Thumb = null;
        OpenClip(clip);
    }
    double Wide { get { return Math.Max(1, Find<Canvas>("Trim").ActualWidth - 16); } }
    double TimeAt(double x) { return info == null ? 0 : Math.Max(0, Math.Min(info.Duration, (x - 8) / Wide * info.Duration)); }
    double XOf(double t) { return 8 + t / Math.Max(0.1, info.Duration) * Wide; }
    // Only the start needs re-encoding to be exact. If it already sits on a keyframe, the fast way is just as precise.
    Edit CurrentEdit() { return new Edit { Start = from, End = to, Exact = from - Media.FastStart(info, from) > 0.008, Crop = LiveCrop(), Frame = frame }; }

    const double RulerHeight = 24, VideoRow = 40, TrackRow = 32, Gap = 4;
    readonly List<Wave> waves = new List<Wave>();

    void PaintRuler() {
        var ruler = Find<Canvas>("Ruler");
        ruler.Children.Clear();
        if (info == null) return;
        double step = new double[] { 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1200, 1800, 3600 }.FirstOrDefault(s => s / info.Duration * Wide >= 72);
        if (step == 0) step = 7200;
        for (double t = 0; t <= info.Duration; t += step) {
            var tick = new Rectangle { Width = 1, Height = 6, Fill = Color("border-strong") };
            Canvas.SetLeft(tick, XOf(t)); Canvas.SetTop(tick, RulerHeight - 8);
            ruler.Children.Add(tick);
            if (XOf(t) + 36 > 8 + Wide) continue;                  // no room left for the words
            var text = Text(Clock(t), "caption", "text-subtle");
            Canvas.SetLeft(text, XOf(t) + 5); Canvas.SetTop(text, 4);
            ruler.Children.Add(text);
        }
    }
    void PaintTrim() {
        if (info == null) return;
        var back = Find<Border>("TrimBack"); Canvas.SetLeft(back, 8); back.Width = Wide;
        var keep = Find<Border>("TrimKeep"); Canvas.SetLeft(keep, XOf(from)); keep.Width = Math.Max(0, XOf(to) - XOf(from));
        Canvas.SetLeft(Find<Thumb>("TrimStart"), XOf(from) - 8);
        Canvas.SetLeft(Find<Thumb>("TrimEnd"), XOf(to) - 8);
        foreach (var w in waves) { Canvas.SetLeft(w, 8); w.Width = Wide; w.From = from / info.Duration; w.To = to / info.Duration; w.InvalidateVisual(); }
        Find<TextBlock>("LengthText").Text = Clock(to - from, true);
        Find<TextBlock>("LengthNote").Text = to - from > info.Duration - 0.05 ? "Whole clip" : "of " + Clock(info.Duration, true);
        PaintDiscordNote();
        PaintPlayhead();
    }
    void PaintPlayhead() {
        if (info == null) return;
        Canvas.SetLeft(Find<Rectangle>("Playhead"), XOf(position) - 1);
        Find<TextBlock>("Position").Text = Clock(position, true) + " / " + Clock(info.Duration, true);
    }
    void PaintDiscordNote() {
        double limit = Settings.Get("discord_limit_mb", 20.0);
        var edit = CurrentEdit();
        var plan = Media.PlanForSize(info, edit, limit);
        string plain = limit >= 1000 ? "1 GB" : limit + " MB";
        Find<TextBlock>("DiscordNote").Text = !plan.Reencode ? "Full quality. Fits your " + plain + " limit." :
            plan.Height == edit.Height(info) && plan.VideoMbps >= Math.Min(20, Media.FullMbps(edit.Width(info), edit.Height(info)) * 0.99) ? "High quality. Fits your " + plain + " limit." :
            string.Format("Compressed to {0}p to fit your {1} limit. Trim it shorter for better quality.", plan.Height, plain);
    }
    void PaintStar() {
        var icon = Find<System.Windows.Shapes.Path>("StarIcon");
        icon.Fill = open.Favorite ? Color("on-accent") : null;
        icon.Stroke = Color(open.Favorite ? "on-accent" : "text-muted");
    }
    void PaintName() { Find<TextBlock>("ClipName").Text = open.Named ? open.Name : open.Game + " · " + open.About; }

    // One row per sound: its name and volume on the left, its waveform on the timeline.
    void BuildTracks() {
        var names = Find<StackPanel>("Mixer"); var lanes = Find<Canvas>("Waves");
        names.Children.Clear(); lanes.Children.Clear(); waves.Clear();
        foreach (var track in info.Parts) {
            var wave = new Wave { Track = track, Height = TrackRow };
            Canvas.SetTop(wave, RulerHeight + VideoRow + Gap + waves.Count * (TrackRow + Gap));
            waves.Add(wave);
            lanes.Children.Add(wave);
            names.Children.Add(TrackName(track, wave));
        }
        double height = RulerHeight + VideoRow + waves.Count * (TrackRow + Gap);
        Find<Canvas>("Trim").Height = height;
        Find<Rectangle>("Playhead").Height = height - 18;
    }
    UIElement TrackName(Track track, Wave wave) {
        var icon = Glyph("sound"); var popIcon = Glyph("sound");
        var shown = Text("", "caption"); shown.VerticalAlignment = VerticalAlignment.Center;
        var open = new Button { Style = StyleOf("ghost"), Content = icon, ToolTip = track.Title + " volume" };
        System.Windows.Automation.AutomationProperties.SetName(open, track.Title + " volume");

        var mute = new Button { Style = StyleOf("ghost"), Content = popIcon, ToolTip = "Mute", Margin = new Thickness(0, 0, 8, 0) };
        var slider = new Slider { Width = 160, Minimum = 0, Maximum = 2, Value = track.Volume, SmallChange = 0.05, LargeChange = 0.1, VerticalAlignment = VerticalAlignment.Center };
        System.Windows.Automation.AutomationProperties.SetName(slider, track.Title + " volume");
        var value = Text("100%", "caption", "text"); value.Width = 44; value.TextAlignment = TextAlignment.Right; value.VerticalAlignment = VerticalAlignment.Center;
        var line = new StackPanel { Orientation = Orientation.Horizontal };
        line.Children.Add(mute); line.Children.Add(slider); line.Children.Add(value);
        var pop = new Popup { PlacementTarget = open, Placement = PlacementMode.Top, StaysOpen = false, AllowsTransparency = true, VerticalOffset = -4,
            Child = new Border { Background = Color("surface-2"), BorderBrush = Color("border"), BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(6), Padding = new Thickness(8, 8, 12, 8), Child = line } };

        Action paint = () => {
            string percent = Math.Round(track.Volume * 100) + "%";
            icon.Data = popIcon.Data = (Geometry)Application.Current.Resources[track.Level == 0 ? "i-muted" : "i-sound"];
            value.Text = track.Muted ? "Off" : percent;
            shown.Text = track.Muted ? "Off" : percent == "100%" ? "" : percent;
            slider.IsEnabled = !track.Muted;
            mute.ToolTip = track.Muted ? "Unmute" : "Mute";
            wave.InvalidateVisual();
        };
        paint();
        mute.Click += (s, e) => { track.Muted = !track.Muted; paint(); remix.Stop(); remix.Start(); EditsChanged(); };
        slider.ValueChanged += (s, e) => {
            track.Volume = Math.Abs(slider.Value - 1) < 0.04 ? 1 : slider.Value;          // easy to get back to 100%
            paint(); remix.Stop(); remix.Start(); EditsChanged();
        };
        // Clicking the button while its popup is open closes the popup first; don't open it right back up.
        int closed = 0;
        pop.Closed += (s, e) => closed = Environment.TickCount;
        open.Click += (s, e) => { if (Environment.TickCount - closed > 250) { pop.IsOpen = true; slider.Focus(); } };

        var row = new DockPanel();
        DockPanel.SetDock(open, Dock.Right); DockPanel.SetDock(shown, Dock.Right);
        var name = Text(track.Title, "label", Wave.ColorOf(track) + "-bright"); name.VerticalAlignment = VerticalAlignment.Center; name.TextTrimming = TextTrimming.CharacterEllipsis;
        row.Children.Add(open); row.Children.Add(shown); row.Children.Add(pop); row.Children.Add(name);
        return new Border { Height = TrackRow, Margin = new Thickness(0, 0, 0, Gap), Background = Color("surface-2"), CornerRadius = new CornerRadius(4), Padding = new Thickness(12, 0, 0, 0), Child = row };
    }

    void ShowResult(string color, string text) {
        Find<DockPanel>("Result").Visibility = text == null ? Visibility.Collapsed : Visibility.Visible;
        Find<TextBlock>("DiscordNote").Visibility = text == null ? Visibility.Visible : Visibility.Collapsed;
        if (text == null) return;
        Find<Ellipse>("ResultDot").Fill = Color(color);
        Find<TextBlock>("ResultText").Text = text;
    }

    void ShowWorkNote(string color, string text) {                 // on the library page, for a save or send that outlived the editor
        Find<StackPanel>("WorkNote").Visibility = Visibility.Visible;
        Find<Ellipse>("WorkDot").Fill = Color(color);
        Find<TextBlock>("WorkText").Text = text;
    }

    enum Goal { Save, Copy, Send }
    async void Export(Goal goal) {
        if (info == null || work != null) return;
        EndCrop(true);
        var clip = open; var media = info; var edit = CurrentEdit();
        bool discord = goal != Goal.Save;
        string folder = discord ? Discord.SharedFolder() : Path.GetDirectoryName(clip.Path);
        string name = clip.Name + (goal == Goal.Copy ? "" : goal == Goal.Send ? " (sent)" : " (edited)"), target = Path.Combine(folder, name + ".mp4");
        for (int n = 2; !discord && File.Exists(target); n++) target = Path.Combine(folder, name + " " + n + ".mp4");
        double limit = Settings.Get(goal == Goal.Send ? "discord_server_mb" : "discord_limit_mb", 20.0);

        work = new CancellationTokenSource();
        workName = clip.Named ? clip.Name : clip.Game + " · " + clip.When;
        workClip = clip;
        ShowResult(null, null);
        Find<TextBlock>("DiscordNote").Visibility = Visibility.Hidden;
        Find<Button>("CopyDiscord").IsEnabled = Find<Button>("SendDiscord").IsEnabled = Find<Button>("SaveCopy").IsEnabled = false;
        Find<StackPanel>("Progress").Visibility = Find<Button>("Cancel").Visibility = Visibility.Visible;
        Find<TextBlock>("ProgressText").Text = goal == Goal.Copy ? "Preparing for Discord" : goal == Goal.Send ? "Making it fit" : "Saving";
        Action<double> show = p => Dispatcher.BeginInvoke(new Action(() => {
            Find<Border>("ProgressBar").Width = 200 * p;
            Find<TextBlock>("ProgressValue").Text = Math.Round(p * 100) + "%";
        }));
        show(0);
        string color = "success", message;
        try {
            var token = work.Token;
            await Task.Run(() => Media.Export(clip.Path, target, media, edit, discord, limit, show, token));
            if (goal == Goal.Send) {
                Find<TextBlock>("ProgressText").Text = "Sending";
                show(0);
                try { await Task.Run(() => Discord.Post(Discord.Link, "", target, clip.Name + ".mp4", 0, show, token)); }
                finally { try { File.Delete(target); } catch { } }
                message = "Sent to your Discord channel.";
            } else if (discord) {
                CopyFile(target);
                message = string.Format("Copied, {0:0.0} MB. Press Ctrl+V in Discord.", new FileInfo(target).Length / 1e6);
            } else message = "Saved as “" + Path.GetFileNameWithoutExtension(target) + "”.";
        } catch (OperationCanceledException) { color = "text-subtle"; message = "Cancelled."; }
        catch (Exception e) { color = "danger"; message = "That didn't work: " + e.Message; }
        work.Dispose();
        work = null;
        Find<StackPanel>("Progress").Visibility = Find<Button>("Cancel").Visibility = Visibility.Collapsed;
        if (open == null) { ShowWorkNote(color, workName + ": " + message); return; }
        Find<StackPanel>("WorkNote").Visibility = Visibility.Collapsed;   // back in the editor (after a rename): the result shows here
        Find<Button>("CopyDiscord").IsEnabled = Find<Button>("SendDiscord").IsEnabled = Find<Button>("SaveCopy").IsEnabled = info != null;
        ShowResult(color, open == clip ? message : workName + ": " + message);       // even if another clip has been opened since: then it says which one
    }

    static bool Silent = false;                                    // for tests: no sound, and the clipboard is left alone
    static void CopyFile(string path) {
        if (Silent) return;
        for (int i = 0; ; i++) {
            try { Clipboard.SetFileDropList(new StringCollection { path }); return; }
            catch (System.Runtime.InteropServices.COMException) { if (i >= 10) throw new Exception("another app is using the clipboard. Try again."); Thread.Sleep(50); }
        }
    }
    void DeleteClip() {
        if (!Confirm("Delete this clip?", "It goes to the Recycle Bin, so you can still get it back.", "Delete")) return;
        DeleteNow();
    }
    void DeleteNow() {
        if (work != null && open.Path == workClip.Path) { ShowResult("danger", "Not deleted: this clip is being saved or sent. Wait for that to finish, or press Cancel."); return; }
        string path = open.Path;
        // With the clip list showing, carry on with the next clip instead of leaving the editor.
        var list = DrawerOpen ? DrawerClips().ToList() : new List<Clip>();
        int at = list.FindIndex(c => c.Path == path);
        var next = list.Count < 2 || at < 0 ? null : at + 1 < list.Count ? list[at + 1] : list[at - 1];
        var clip = open;
        CloseEditor();                                             // the player and the waveforms hold the file open
        string problem = null;
        for (int i = 0; i < 40 && !IsFree(path); i++) Thread.Sleep(50);
        if (!IsFree(path)) problem = "Not deleted: another program is using this clip.";
        else try { Microsoft.VisualBasic.FileIO.FileSystem.DeleteFile(path, Microsoft.VisualBasic.FileIO.UIOption.OnlyErrorDialogs, Microsoft.VisualBasic.FileIO.RecycleOption.SendToRecycleBin); }
        catch (Exception e) { problem = "Not deleted: " + e.Message; }
        if (problem != null && File.Exists(path)) { OpenClip(clip); ShowResult("danger", problem); return; }
        if (clip.Favorite) ClipStore.SetFavorite(clip, false);
        try { EditStore.Set(path, null); } catch { }
        clips.RemoveAll(c => c.Path == path && !File.Exists(path));
        if (next == null) { ShowLibrary(); return; }
        ShowDrawerClips();
        OpenClip(next);
    }

    // Asking first avoids Windows' own "File In Use" box.
    static bool IsFree(string path) {
        if (!File.Exists(path)) return true;
        try { using (File.Open(path, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) return true; } catch (IOException) { return false; } catch (UnauthorizedAccessException) { return true; }
    }

    void StartRename() {
        var box = Find<TextBox>("NameBox");
        box.Text = open.Name;
        box.Visibility = Visibility.Visible;
        Find<TextBlock>("ClipName").Visibility = Visibility.Collapsed;
        box.Focus();
        box.SelectAll();
    }
    void EndRename(bool keep) {
        var box = Find<TextBox>("NameBox");
        if (box.Visibility != Visibility.Visible) return;
        box.Visibility = Visibility.Collapsed;
        Find<TextBlock>("ClipName").Visibility = Visibility.Visible;
        if (!keep || open == null || box.Text.Trim() == open.Name) return;
        var clip = open;
        string name = box.Text;
        CloseEditor();
        string problem = null;
        for (int i = 0; i < 20; i++) {
            try {
                string old = clip.Path;
                ClipStore.Rename(clip, name);
                int at = clips.FindIndex(c => c.Path == old);      // the list may hold its own copy of this clip
                if (at >= 0) clips[at] = clip;
                break;
            }
            catch (IOException e) { Thread.Sleep(50); problem = i == 19 ? e.Message : null; }
            catch (Exception e) { problem = e.Message; break; }
        }
        ShowDrawerClips();
        OpenClip(clip);
        if (problem != null) ShowResult("danger", problem);
    }

    void OnKey(object sender, KeyEventArgs e) {
        if (Find<Grid>("SettingsPage").Visibility == Visibility.Visible) { if (e.Key == Key.Escape && !capturing) { ShowLibrary(); e.Handled = true; } return; }
        if (open == null || Find<ComboBox>("Shape").IsDropDownOpen) return;       // the open list has its own keys
        if (e.Key == Key.F && Keyboard.Modifiers == ModifierKeys.Control) { ShowDrawer(true); e.Handled = true; return; }
        bool plain = Keyboard.Modifiers == ModifierKeys.None;
        // Esc always cancels a crop, even with Shift or Ctrl held; C and Enter keep it only on their own (Ctrl+C is copy).
        if (cropping && !(Keyboard.FocusedElement is TextBox) &&
            (e.Key == Key.Escape || plain && (e.Key == Key.C || e.Key == Key.Enter && !(Keyboard.FocusedElement is ButtonBase)))) { EndCrop(e.Key != Key.Escape); e.Handled = true; return; }
        if (DrawerOpen && e.Key == Key.Escape && Find<TextBox>("NameBox").Visibility != Visibility.Visible) { ShowDrawer(false); e.Handled = true; return; }
        if (Keyboard.FocusedElement is TextBox) return;
        bool slider = Keyboard.FocusedElement is Slider;
        var handle = Keyboard.FocusedElement as Thumb;
        double step = (Keyboard.Modifiers & ModifierKeys.Shift) != 0 ? 1 : 1.0 / 60;
        switch (e.Key) {
            case Key.Space: TogglePlay(); break;
            case Key.C: if (Keyboard.Modifiers != ModifierKeys.None) return; StartCrop(); break;
            case Key.I: MoveStart(position); LoopRange(); break;
            case Key.O: MoveEnd(position); LoopRange(); break;
            case Key.Left: case Key.Right:
                if (slider) return;
                double by = e.Key == Key.Left ? -step : step;
                if (handle == Find<Thumb>("TrimStart")) { MoveStart(from + by); LoopRange(); }
                else if (handle == Find<Thumb>("TrimEnd")) { MoveEnd(to + by); LoopRange(); }
                else { if (player != null) player.Set("pause", true); SeekTo(position + by); }
                break;
            case Key.Escape: ShowLibrary(); break;
            case Key.Delete: DeleteClip(); break;
            default: return;
        }
        e.Handled = true;
    }
}
