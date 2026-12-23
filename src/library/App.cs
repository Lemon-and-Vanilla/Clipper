// The library window: the clip grid. The editor and settings pages are in their own files.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using System.Windows.Threading;
using Path = System.IO.Path;

[assembly: System.Runtime.Versioning.TargetFramework(".NETFramework,Version=v4.8")]
[assembly: System.Reflection.AssemblyTitle("Clipper")]

public static class Program {
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int how);
    [DllImport("user32.dll")] static extern bool IsIconic(IntPtr h);
    static EventWaitHandle settingsEvent, clipsEvent;

    [STAThread]
    static int Main(string[] args) {
        if (args.Length == 2 && args[0] == "--send") return Discord.SendFromTray(args[1]);
        if (args.Length == 1 && args[0] == "--check-update") return Updates.CheckFromTray();
        if (args.Length == 1 && args[0] == "--download-update") return Updates.DownloadFromTray();
        bool first;
        using (var once = new Mutex(true, "ClipperLibraryRunning", out first)) {
            settingsEvent = new EventWaitHandle(false, EventResetMode.AutoReset, "ClipperLibrarySettings");
            clipsEvent = new EventWaitHandle(false, EventResetMode.AutoReset, "ClipperLibraryClips");
            if (!first) {                                         // already open: bring it forward
                foreach (var p in Process.GetProcessesByName("library").Where(p => p.MainWindowHandle != IntPtr.Zero)) {
                    if (IsIconic(p.MainWindowHandle)) ShowWindow(p.MainWindowHandle, 9);
                    SetForegroundWindow(p.MainWindowHandle);
                }
                if (args.Contains("--settings")) settingsEvent.Set();
                if (args.Contains("--clips")) clipsEvent.Set();               // a clip was just saved: show the list
                return 0;
            }
            Task.Run(() => { ClipStore.SweepUnfinished(new Settings().ClipsFolder); ClipStore.SweepUnfinished(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "Clips")); });
            var app = new Application { ShutdownMode = ShutdownMode.OnMainWindowClose };
            app.DispatcherUnhandledException += (s, e) => {
                try { File.AppendAllText(Path.Combine(Data.Folder, "library.log"), DateTime.Now + " " + e.Exception + "\r\n"); } catch { }
                MessageBox.Show(e.Exception.Message, "Clipper");
                e.Handled = true;
            };
            app.Resources.MergedDictionaries.Add((ResourceDictionary)Load("Lumen.xaml"));
            app.Resources.MergedDictionaries.Add((ResourceDictionary)Load("Theme.xaml"));
            app.Startup += (o, start) => {
                var window = new LibraryWindow();
                app.MainWindow = window;
                ThreadPool.RegisterWaitForSingleObject(settingsEvent, (s, t) => window.Dispatcher.BeginInvoke(new Action(window.ShowSettings)), null, -1, false);
                ThreadPool.RegisterWaitForSingleObject(clipsEvent, (s, t) => window.Dispatcher.BeginInvoke(new Action(window.ShowLibrary)), null, -1, false);
                window.Show();
                if (args.Contains("--settings")) window.ShowSettings();
            };
            app.Run();
            GC.KeepAlive(once);
            return 0;
        }
    }
    public static object Load(string name) {
        using (var s = typeof(Program).Assembly.GetManifestResourceStream(name)) return XamlReader.Load(s);
    }
}

public partial class LibraryWindow : Window {
    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr h, int what, ref int value, int size);

    readonly Grid root;
    public readonly Settings Settings = new Settings();
    List<Clip> clips = new List<Clip>();
    string filter = "";                                           // "" all, "*" favorites, otherwise a game
    bool filling;                                                 // the drop-downs are being filled by us, not used
    FileSystemWatcher watcher;
    readonly DispatcherTimer rescan = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(400) };
    int columns;
    const double CardWidth = 264, CardGap = 16;

    T Find<T>(string name) where T : class { return (T)root.FindName(name); }
    public static Brush Color(string name) { return (Brush)Application.Current.Resources[name]; }
    public static Style StyleOf(string name) { return (Style)Application.Current.Resources[name]; }
    public static System.Windows.Shapes.Path Glyph(string name, double size = 16) {
        return new System.Windows.Shapes.Path { Data = (Geometry)Application.Current.Resources["i-" + name], Style = StyleOf("icon"), Width = size, Height = size };
    }
    public static TextBlock Text(string text, string style = null, string color = null) {
        var t = new TextBlock { Text = text };
        if (style != null) t.Style = StyleOf(style);
        if (color != null) t.Foreground = Color(color);
        return t;
    }

    public LibraryWindow() {
        Title = "Clipper";
        Width = 1280; Height = 860; MinWidth = 960; MinHeight = 640;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        Background = Color("bg");
        UseLayoutRounding = true;
        TextOptions.SetTextFormattingMode(this, TextFormattingMode.Display);
        // Lumen's font list: Montserrat when its files are in the "fonts" folder, otherwise Segoe UI.
        string fonts = Path.Combine(Media.Folder, "fonts");
        bool own = Directory.Exists(fonts) && Directory.GetFiles(fonts, "Montserrat*.ttf").Length > 0;
        FontFamily = own ? new FontFamily(new Uri(fonts + "\\"), "./#Montserrat, Segoe UI Variable Text, Segoe UI") : new FontFamily("Segoe UI Variable Text, Segoe UI");
        root = (Grid)Program.Load("Window.xaml");
        Content = root;
        try { Icon = AppIcon(); } catch { }

        SourceInitialized += (s, e) => {
            int on = 1, color = 0x100D0B;                         // dark title bar in Lumen's bg (written blue-green-red)
            var h = new WindowInteropHelper(this).Handle;
            DwmSetWindowAttribute(h, 20, ref on, 4);
            DwmSetWindowAttribute(h, 35, ref color, 4);
        };
        Find<Button>("OpenFolder").Click += (s, e) => {
            try { Directory.CreateDirectory(Settings.ClipsFolder); Process.Start("explorer.exe", Media.Quote(Settings.ClipsFolder)); }
            catch (Exception) { ShowWorkNote("danger", "Clips folder not found: " + Settings.ClipsFolder + ". Is the drive plugged in?"); }    // a drive that isn't there can't be made
        };
        Find<Button>("OpenSettings").Click += (s, e) => ShowSettings();
        Find<Button>("SettingsBack").Click += (s, e) => ShowLibrary();
        var search = Find<TextBox>("Search");
        search.TextChanged += (s, e) => { Find<TextBlock>("SearchHint").Visibility = search.Text == "" ? Visibility.Visible : Visibility.Collapsed; ShowClips(); };
        rescan.Tick += (s, e) => { rescan.Stop(); Reload(); };
        SizeChanged += (s, e) => { if (Columns() != columns) ShowClips(); };
        var sort = Find<ComboBox>("Sort");
        foreach (var t in new[] { "Newest first", "Oldest first", "Largest first" }) sort.Items.Add(t);
        sort.SelectedIndex = 0;
        sort.SelectionChanged += (s, e) => ShowClips();
        Find<ComboBox>("Filter").SelectionChanged += (s, e) => {
            int at = Find<ComboBox>("Filter").SelectedIndex;
            if (filling || at < 0) return;
            filter = at == 0 ? "" : at == 1 ? "*" : (string)Find<ComboBox>("Filter").SelectedItem;
            ShowClips();
        };
        Find<Button>("StartAgent").Click += (s, e) => { try { Process.Start(Path.Combine(Media.Folder, "agent.exe")); } catch (Exception x) { MessageBox.Show(this, x.Message, "Clipper"); } };
        var status = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        status.Tick += (s, e) => { if (Find<Grid>("LibraryPage").Visibility == Visibility.Visible && WindowState != WindowState.Minimized) ShowStatus(); };
        status.Start();
        ShowStatus();
        SetUpEditor();
        PreviewKeyDown += OnKey;
        Closed += (s, e) => { if (work != null) work.Cancel(); CloseEditor(); StopMeter(); };
        Watch();
        Reload();
    }

    static BitmapSource AppIcon() {
        var v = new DrawingVisual();
        using (var d = v.RenderOpen()) {
            var g = new StreamGeometry();
            using (var c = g.Open()) { c.BeginFigure(new Point(23, 7.5), false, false); c.ArcTo(new Point(23, 24.5), new Size(11, 11), 0, true, SweepDirection.Clockwise, true, true); }
            d.DrawEllipse(null, new Pen(Color("text"), 3), new Point(16, 16), 12, 12);
            d.DrawEllipse(Color("success"), null, new Point(16, 16), 6, 6);
        }
        var b = new RenderTargetBitmap(32, 32, 96, 96, PixelFormats.Pbgra32);
        b.Render(v);
        return b;
    }

    void Watch() {
        if (watcher != null) watcher.Dispose();
        watcher = null;
        if (!Directory.Exists(Settings.ClipsFolder)) return;
        watcher = new FileSystemWatcher(Settings.ClipsFolder) { IncludeSubdirectories = true, NotifyFilter = NotifyFilters.FileName | NotifyFilters.DirectoryName };
        Action again = () => Dispatcher.BeginInvoke(new Action(() => { rescan.Stop(); rescan.Start(); }));
        watcher.Created += (s, e) => again(); watcher.Deleted += (s, e) => again(); watcher.Renamed += (s, e) => again();
        try { watcher.EnableRaisingEvents = true; } catch { }
    }

    int scan;
    void Reload() {
        int mine = ++scan;
        string folder = Settings.ClipsFolder;
        Task.Run(() => ClipStore.Scan(folder)).ContinueWith(t => {
            if (mine != scan) return;
            clips = t.IsFaulted ? new List<Clip>() : t.Result;
            ShowFilters();
            ShowClips();
            ShowDrawerClips();
            ShowSpace();
        }, TaskScheduler.FromCurrentSynchronizationContext());
    }

    void ShowSpace() {
        try {
            var drive = new DriveInfo(Path.GetPathRoot(Settings.ClipsFolder));
            double gb = drive.AvailableFreeSpace / 1e9;
            Find<StackPanel>("LowSpace").Visibility = gb < 50 ? Visibility.Visible : Visibility.Collapsed;
            Find<TextBlock>("LowSpaceText").Text = string.Format("Low space: {0:0} GB left on {1}", gb, drive.Name.TrimEnd('\\'));
        } catch { }
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowW(string cls, string name);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr h, System.Text.StringBuilder text, int size);
    // The tray app keeps its status in its hidden window's title: light, word, detail and problem, split by tabs.
    void ShowStatus() {
        var tray = FindWindowW("ClipperAgent", null);
        var title = new System.Text.StringBuilder(600);
        if (tray != IntPtr.Zero) GetWindowTextW(tray, title, title.Capacity);
        var part = title.ToString().Split('\t');
        bool known = part.Length >= 4;
        string color = tray == IntPtr.Zero ? "danger" : !known || part[0] == "0" ? "text-subtle" : part[0] == "1" ? "success" : part[0] == "2" ? "warning" : "danger";
        Find<Ellipse>("StateDot").Fill = Color(color);
        Find<TextBlock>("StateText").Text = tray == IntPtr.Zero ? "Not running. Your games aren't being recorded." : !known ? "Running" : part[1] + " · " + part[2].Split(new[] { " · last " }, StringSplitOptions.None)[0];
        Find<TextBlock>("StateNote").Text = known ? part[3] : "";
        Find<TextBlock>("StateNote").ToolTip = known && part[3] != "" ? part[3] : null;
        Find<Button>("StartAgent").Visibility = tray == IntPtr.Zero ? Visibility.Visible : Visibility.Collapsed;
        Settings.Load();
        Find<TextBlock>("CaptureText").Text = "Last " + Settings.Get("clip_seconds", 30.0) + " s  ·  60 fps";
        Find<TextBlock>("HotkeyText").Text = Settings.Get("hotkey", "Alt+F8");
    }

    void ShowFilters() {
        var box = Find<ComboBox>("Filter");
        var games = clips.GroupBy(c => c.Game).OrderByDescending(g => g.Max(c => c.Time)).Select(g => g.Key).ToList();
        if (filter != "" && filter != "*" && !games.Contains(filter)) filter = "";
        filling = true;
        box.Items.Clear();
        box.Items.Add("All games"); box.Items.Add("Favorites");
        foreach (var g in games) box.Items.Add(g);
        box.SelectedIndex = filter == "" ? 0 : filter == "*" ? 1 : games.IndexOf(filter) + 2;
        filling = false;
    }

    int Columns() { return Math.Max(1, (int)((ActualWidth - 32 - 22 - 16 + CardGap - 10) / (CardWidth + CardGap))); }

    void ShowClips() {
        if (!IsLoaded && ActualWidth == 0) { Loaded += (s, e) => ShowClips(); return; }
        string find = Find<TextBox>("Search").Text;
        int sort = Find<ComboBox>("Sort").SelectedIndex;
        var shown = clips.Where(c => (filter == "" || (filter == "*" ? c.Favorite : c.Game == filter)) && Matches(c, find));
        if (sort == 1) shown = shown.OrderBy(c => c.Time); else if (sort == 2) shown = shown.OrderByDescending(c => c.Bytes);
        columns = Columns();
        // One list item per row of cards, so only the rows on screen exist. Thousands of clips stay quick.
        var rows = new List<ClipRow>();
        int total = 0;
        string day = null;
        foreach (var c in shown) {
            string its = sort == 2 ? "" : c.Day;                   // a heading for each day, unless sorted by size
            if (its != day || rows[rows.Count - 1].Clips.Count == columns) rows.Add(new ClipRow { Owner = this, Clips = new List<Clip>(), Day = its != day ? its : "", Columns = columns });
            day = its;
            rows[rows.Count - 1].Clips.Add(c);
            total++;
        }
        Find<TextBlock>("ListTitle").Text = filter == "" ? "All clips" : filter == "*" ? "Favorites" : filter;
        var grid = Find<ListBox>("Grid");
        if (grid.ItemTemplate == null) grid.ItemTemplate = new DataTemplate { VisualTree = new FrameworkElementFactory(typeof(RowPanel)) };
        double at = Scroller(grid) == null ? 0 : Scroller(grid).VerticalOffset;
        grid.ItemsSource = rows;
        if (Scroller(grid) != null) Scroller(grid).ScrollToVerticalOffset(at);
        Find<TextBlock>("Count").Text = total.ToString();
        Find<StackPanel>("Empty").Visibility = total == 0 ? Visibility.Visible : Visibility.Collapsed;
        bool nothing = clips.Count == 0, gone = nothing && !Directory.Exists(Path.GetPathRoot(Settings.ClipsFolder));       // the drive is missing; a folder not made yet is just "no clips"
        Find<TextBlock>("EmptyTitle").Text = gone ? "Clips folder not found" : nothing ? "No clips yet" : "Nothing matches";
        Find<TextBlock>("EmptyText").Text = gone ? "Clipper looks for clips in " + Settings.ClipsFolder + ". If that's on a drive that isn't plugged in, plug it in. Otherwise pick another folder in Settings."
            : nothing ? "Start a game and press " + Settings.Get("hotkey", "Alt+F8") + " after something good happens." : "Try a different search or filter.";
    }
    static ScrollViewer Scroller(DependencyObject o) {
        if (VisualTreeHelper.GetChildrenCount(o) == 0) return null;
        return VisualTreeHelper.GetChild(o, 0) as ScrollViewer;
    }

    void ShowPage(string page) {
        foreach (var p in new[] { "LibraryPage", "EditorPage", "SettingsPage" }) Find<Grid>(p).Visibility = p == page ? Visibility.Visible : Visibility.Collapsed;
    }
    public void ShowLibrary() { CloseEditor(); StopMeter(); ShowPage("LibraryPage"); Title = "Clipper"; Watch(); Reload(); }
    public void ShowSettings() { CloseEditor(); ShowPage("SettingsPage"); BuildSettings(); Activate(); }

    public static string Clock(double seconds, bool tenths = false) {
        if (seconds < 0) seconds = 0;
        int whole = (int)(tenths ? seconds : Math.Round(seconds));
        string t = (whole >= 3600 ? whole / 3600 + ":" + (whole / 60 % 60).ToString("00") : (whole / 60).ToString()) + ":" + (whole % 60).ToString("00");
        return tenths ? t + "." + (int)((seconds - whole) * 10) : t;
    }

    public bool Confirm(string title, string text, string yes) {
        var box = new Window { Owner = this, WindowStartupLocation = WindowStartupLocation.CenterOwner, WindowStyle = WindowStyle.None, AllowsTransparency = true, Background = Brushes.Transparent,
            SizeToContent = SizeToContent.WidthAndHeight, ShowInTaskbar = false, FontFamily = FontFamily, Title = title };
        var no = new Button { Content = "Cancel", Style = StyleOf("secondary"), IsCancel = true, Margin = new Thickness(0, 0, 8, 0) };
        var ok = new Button { Content = yes, Style = StyleOf("primary") };
        ok.Click += (s, e) => box.DialogResult = true;
        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 24, 0, 0) };
        buttons.Children.Add(no); buttons.Children.Add(ok);
        var all = new StackPanel { Width = 328 };
        all.Children.Add(Text(title, "title", "text"));
        var body = Text(text, null, "text-muted"); body.TextWrapping = TextWrapping.Wrap; body.Margin = new Thickness(0, 8, 0, 0); body.FontSize = 14;
        all.Children.Add(body); all.Children.Add(buttons);
        box.Content = new Border { Background = Color("surface-1"), BorderBrush = Color("border"), BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(6), Padding = new Thickness(16), Child = all };
        no.Loaded += (s, e) => no.Focus();
        return box.ShowDialog() == true;
    }
}

public class ClipRow { public LibraryWindow Owner; public List<Clip> Clips; public string Day; public int Columns; }

// One row of clip cards. Rows are reused while scrolling.
public class RowPanel : StackPanel {
    public RowPanel() {
        Margin = new Thickness(0, 0, 0, 16);
        DataContextChanged += (s, e) => Build();
    }
    void Build() {
        Children.Clear();
        var row = DataContext as ClipRow;
        if (row == null) return;
        if (row.Day != "") { var day = LibraryWindow.Text(row.Day, "label", "text-muted"); day.Margin = new Thickness(0, 8, 0, 12); Children.Add(day); }
        var cards = new System.Windows.Controls.Primitives.UniformGrid { Rows = 1, Columns = row.Columns, Margin = new Thickness(0, 0, -6, 0) };      // the cards share the width
        foreach (var c in row.Clips) cards.Children.Add(Card(c, row.Owner));
        Children.Add(cards);
    }
    UIElement Card(Clip clip, LibraryWindow owner) {
        var picture = new Image { Stretch = Stretch.UniformToFill, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };
        var length = LibraryWindow.Text("", "caption", "text");
        var badge = new Border { Background = LibraryWindow.Color("surface-1"), CornerRadius = new CornerRadius(2), Padding = new Thickness(6, 2, 6, 2), Margin = new Thickness(8), HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Bottom, Child = length, Visibility = Visibility.Collapsed };
        var star = LibraryWindow.Glyph("star");
        Action paintStar = () => { star.Stroke = LibraryWindow.Color(clip.Favorite ? "on-accent" : "text-muted"); star.Fill = clip.Favorite ? LibraryWindow.Color("on-accent") : null; };
        paintStar();
        var starButton = new Button { Style = LibraryWindow.StyleOf("ghost"), Content = star, ToolTip = "Favorite", HorizontalAlignment = HorizontalAlignment.Right };
        starButton.Click += (s, e) => { ClipStore.SetFavorite(clip, !clip.Favorite); paintStar(); e.Handled = true; };

        var frame = new WideFrame { Background = LibraryWindow.Color("surface-1"), ClipToBounds = true };
        frame.Children.Add(picture); frame.Children.Add(badge);
        var name = LibraryWindow.Text(clip.Named ? clip.Name : clip.Game, "label", "text"); name.TextTrimming = TextTrimming.CharacterEllipsis;
        var about = LibraryWindow.Text((clip.Named ? clip.Game + " · " : "") + clip.About, "caption"); about.TextTrimming = TextTrimming.CharacterEllipsis; about.Margin = new Thickness(0, 2, 0, 0);
        var words = new StackPanel { VerticalAlignment = VerticalAlignment.Center }; words.Children.Add(name); words.Children.Add(about);
        var foot = new DockPanel { Margin = new Thickness(12, 8, 6, 10) };
        DockPanel.SetDock(starButton, Dock.Right);
        foot.Children.Add(starButton); foot.Children.Add(words);
        var stack = new StackPanel(); stack.Children.Add(frame); stack.Children.Add(foot);
        var card = new Border { CornerRadius = new CornerRadius(4), Background = LibraryWindow.Color("surface-2"), Child = stack, Cursor = Cursors.Hand, Margin = new Thickness(0, 0, 16, 0), Focusable = true, FocusVisualStyle = LibraryWindow.StyleOf("focus") };
        card.SizeChanged += (s, e) => card.Clip = new RectangleGeometry(new Rect(card.RenderSize), 4, 4);
        card.MouseEnter += (s, e) => card.Background = LibraryWindow.Color("surface-3");
        card.MouseLeave += (s, e) => card.Background = LibraryWindow.Color("surface-2");
        card.MouseLeftButtonUp += (s, e) => owner.OpenClip(clip);
        card.KeyDown += (s, e) => { if (e.Key == Key.Enter) { owner.OpenClip(clip); e.Handled = true; } };
        System.Windows.Automation.AutomationProperties.SetName(card, clip.Game + ", " + clip.Title);

        Thumbs.Show(clip, card, 480, b => picture.Source = b, () => { length.Text = LibraryWindow.Clock(clip.Length); badge.Visibility = Visibility.Visible; });
        return card;
    }
}

// Always 16:9, however wide it is.
public class WideFrame : Grid {
    protected override Size MeasureOverride(Size s) {
        var size = new Size(s.Width, Math.Round(s.Width * 9 / 16));
        base.MeasureOverride(size);
        return size;
    }
}

// Puts a clip's picture and length on a card, making the picture in the background if there isn't one yet.
public static class Thumbs {
    static readonly SemaphoreSlim making = new SemaphoreSlim(2);     // at most two at a time
    public static void Show(Clip clip, FrameworkElement card, int width, Action<BitmapSource> picture, Action length) {
        Action show = () => {
            if (clip.Seconds > 0) length();
            if (clip.Thumb == null) return;
            try {
                var b = new BitmapImage();
                b.BeginInit(); b.CacheOption = BitmapCacheOption.OnLoad; b.DecodePixelWidth = width; b.UriSource = new Uri(clip.Thumb); b.EndInit(); b.Freeze();
                picture(b);
            } catch { }
        };
        if (clip.Thumb != null) { show(); return; }
        var ui = card.Dispatcher;
        Task.Run(async () => {
            await making.WaitAsync();
            // Skip cards that have been scrolled away. The lock stops the grid and the clip list making the same one twice.
            try { if (ui.Invoke(() => PresentationSource.FromVisual(card) != null)) lock (clip) ClipStore.MakeThumb(clip); } catch { } finally { making.Release(); }
            var later = ui.BeginInvoke(show);
        });
    }
}
