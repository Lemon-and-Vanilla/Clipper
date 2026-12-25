// The editor's crop. Drag the box's corners or sides to resize it, its middle to move it, or anywhere outside it to draw
// a new one. Windows can't draw anything over the video player, so while the box is out a still frame from the current
// moment stands in for the video. Once it's done, the player shows only the kept part, and every export is cut to it.
// Next to it is the shape list, which fits what's kept into a phone or square frame with black bars.
using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using System.Windows.Threading;
using Path = System.IO.Path;

public partial class LibraryWindow {
    Crop crop;                                                     // what gets exported; null keeps the whole picture
    PictureFrame frame;                                            // the shape it's fitted into; null keeps its own
    bool cropping;
    Crop cropBefore;                                               // put back if Esc cancels
    double boxX, boxY, boxW, boxH;                                 // the box while it's out, in the clip's own pixels
    Image still;
    Border box, sizeChip;
    TextBlock sizeTag;
    readonly Rectangle[] shade = new Rectangle[4];
    readonly Dictionary<string, Thumb> grips = new Dictionary<string, Thumb>();
    readonly DispatcherTimer stillLater = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(200) };
    CancellationTokenSource stillWork = new CancellationTokenSource();
    int stillsShown;                                               // for tests
    double dragX, dragY, startX, startY, startW, startH;
    bool drawing;

    const double Grip = 24, Edge = 12;     // handles can be grabbed a bit beyond what's drawn; room round the picture for them

    void SetUpCrop() {
        Find<Button>("Crop").Click += (s, e) => StartCrop();
        Find<Button>("CropDone").Click += (s, e) => EndCrop(true);
        Find<Button>("CropReset").Click += (s, e) => { if (info != null) SetBox(0, 0, info.Width, info.Height); };
        var shape = Find<ComboBox>("Shape");
        shape.Items.Add("Original shape");
        foreach (var f in PictureFrame.All) shape.Items.Add(f.Name);
        shape.SelectedIndex = 0;
        shape.SelectionChanged += (s, e) => {
            var chosen = shape.SelectedIndex < 1 ? null : PictureFrame.All[shape.SelectedIndex - 1];
            if (chosen == frame) return;                           // a clip being opened, not a choice
            frame = chosen;
            ShowCrop();
            EditsChanged();
        };
        Find<Border>("PlayerHost").SizeChanged += (s, e) => FitPlayer();
        stillLater.Tick += (s, e) => { stillLater.Stop(); LoadStill(); };

        var layer = Find<Canvas>("CropLayer");
        layer.SizeChanged += (s, e) => PaintCrop();
        still = new Image { Stretch = Stretch.Fill, IsHitTestVisible = false };
        layer.Children.Add(still);
        for (int i = 0; i < 4; i++) { shade[i] = new Rectangle { Fill = Color("bg"), Opacity = 0.72, IsHitTestVisible = false }; layer.Children.Add(shade[i]); }
        box = new Border { BorderBrush = Color("text"), BorderThickness = new Thickness(2), IsHitTestVisible = false };
        layer.Children.Add(box);

        // The middle first, so the corners and sides sit on top of it.
        AddGrip(layer, "move", 0, 0, Cursors.SizeAll, "Move the crop");
        foreach (var side in new[] { "top", "bottom" }) AddGrip(layer, side, 32, 6, Cursors.SizeNS, "Crop " + side);
        foreach (var side in new[] { "left", "right" }) AddGrip(layer, side, 6, 32, Cursors.SizeWE, "Crop " + side);
        AddGrip(layer, "top-left", 16, 16, Cursors.SizeNWSE, "Crop corner");
        AddGrip(layer, "bottom-right", 16, 16, Cursors.SizeNWSE, "Crop corner");
        AddGrip(layer, "top-right", 16, 16, Cursors.SizeNESW, "Crop corner");
        AddGrip(layer, "bottom-left", 16, 16, Cursors.SizeNESW, "Crop corner");

        sizeTag = Text("", "caption", "text");
        sizeChip = new Border { Background = Color("surface-2"), CornerRadius = new CornerRadius(4), Padding = new Thickness(6, 2, 6, 2), IsHitTestVisible = false, Child = sizeTag };
        layer.Children.Add(sizeChip);

        // Pressing outside the box draws a new one from that spot.
        layer.MouseLeftButtonDown += (s, e) => {
            if (!cropping || info == null) return;
            var p = ClipPoint(e.GetPosition(layer));
            dragX = p.X; dragY = p.Y; drawing = true;
            layer.CaptureMouse();
            e.Handled = true;
        };
        layer.MouseMove += (s, e) => {
            if (!drawing) return;
            var p = ClipPoint(e.GetPosition(layer));
            DrawBox(dragX, dragY, p.X, p.Y);
        };
        layer.MouseLeftButtonUp += (s, e) => { if (drawing) { drawing = false; layer.ReleaseMouseCapture(); } };
        layer.LostMouseCapture += (s, e) => drawing = false;      // e.g. switching to another window mid-drag
    }

    void AddGrip(Canvas layer, string name, double markWidth, double markHeight, Cursor cursor, string label) {
        var look = new FrameworkElementFactory(typeof(Grid));
        look.SetValue(Panel.BackgroundProperty, Brushes.Transparent);
        if (markWidth > 0) {
            var mark = new FrameworkElementFactory(typeof(Border));
            mark.SetValue(WidthProperty, markWidth); mark.SetValue(HeightProperty, markHeight);
            mark.SetValue(Border.BackgroundProperty, Color("text"));
            mark.SetValue(Border.BorderBrushProperty, Color("bg"));
            mark.SetValue(Border.BorderThicknessProperty, new Thickness(1));
            mark.SetValue(Border.CornerRadiusProperty, new CornerRadius(2));
            look.AppendChild(mark);
        }
        var grip = new Thumb { Template = new ControlTemplate(typeof(Thumb)) { VisualTree = look }, Cursor = cursor, Width = Grip, Height = Grip, Focusable = false };
        System.Windows.Automation.AutomationProperties.SetName(grip, label);
        grip.DragStarted += (s, e) => { var p = ClipPoint(Mouse.GetPosition(layer), false); dragX = p.X; dragY = p.Y; startX = boxX; startY = boxY; startW = boxW; startH = boxH; };
        grip.DragDelta += (s, e) => { var p = ClipPoint(Mouse.GetPosition(layer), false); DragGrip(name, p.X - dragX, p.Y - dragY); };
        grips[name] = grip;
        layer.Children.Add(grip);
    }

    // Moves one part of the box by dx, dy clip pixels from where the drag started. The box stays inside the picture and
    // never gets smaller than Crop.Smallest.
    void DragGrip(string name, double dx, double dy) {
        if (info == null) return;
        double left = startX, top = startY, right = startX + startW, bottom = startY + startH, min = Crop.Smallest;
        if (name == "move") {
            left = Math.Max(0, Math.Min(info.Width - startW, startX + dx));
            top = Math.Max(0, Math.Min(info.Height - startH, startY + dy));
            SetBox(left, top, startW, startH);
            return;
        }
        if (name.Contains("left")) left = Math.Max(0, Math.Min(right - min, left + dx));
        if (name.Contains("right")) right = Math.Min(info.Width, Math.Max(left + min, right + dx));
        if (name.Contains("top")) top = Math.Max(0, Math.Min(bottom - min, top + dy));
        if (name.Contains("bottom")) bottom = Math.Min(info.Height, Math.Max(top + min, bottom + dy));
        SetBox(left, top, right - left, bottom - top);
    }

    void DrawBox(double x1, double y1, double x2, double y2) {
        double min = Crop.Smallest;
        double left = Math.Min(x1, x2), right = Math.Max(x1, x2), top = Math.Min(y1, y2), bottom = Math.Max(y1, y2);
        // Too small: grow it away from where the drag started, then slide it back inside the picture.
        if (right - left < min) { if (x2 < x1) left = right - min; else right = left + min; }
        if (bottom - top < min) { if (y2 < y1) top = bottom - min; else bottom = top + min; }
        if (left < 0) { right -= left; left = 0; }
        if (right > info.Width) { left = Math.Max(0, left - (right - info.Width)); right = info.Width; }
        if (top < 0) { bottom -= top; top = 0; }
        if (bottom > info.Height) { top = Math.Max(0, top - (bottom - info.Height)); bottom = info.Height; }
        SetBox(left, top, right - left, bottom - top);
    }

    void SetBox(double x, double y, double width, double height) {
        boxX = x; boxY = y; boxW = width; boxH = height;
        PaintCrop();
        PaintDiscordNote();
    }

    Crop LiveCrop() { return cropping && info != null ? Crop.Fit(boxX, boxY, boxW, boxH, info.Width, info.Height) : crop; }

    // Where the clip's picture sits in the crop layer: as large as fits, centered, like the player shows it.
    double pictureScale, pictureX, pictureY;
    void FitPicture() {
        var layer = Find<Canvas>("CropLayer");
        // A margin all round, so handles on the picture's edge aren't cut off.
        pictureScale = Math.Max(0.01, Math.Min((layer.ActualWidth - 2 * Edge) / Math.Max(1, info.Width), (layer.ActualHeight - 2 * Edge) / Math.Max(1, info.Height)));
        pictureX = (layer.ActualWidth - info.Width * pictureScale) / 2;
        pictureY = (layer.ActualHeight - info.Height * pictureScale) / 2;
    }
    Point ClipPoint(Point onScreen, bool inside = true) {
        FitPicture();
        double x = (onScreen.X - pictureX) / Math.Max(0.0001, pictureScale), y = (onScreen.Y - pictureY) / Math.Max(0.0001, pictureScale);
        return inside ? new Point(Math.Max(0, Math.Min(info.Width, x)), Math.Max(0, Math.Min(info.Height, y))) : new Point(x, y);
    }

    void PaintCrop() {
        if (!cropping || info == null) return;
        FitPicture();
        double pw = info.Width * pictureScale, ph = info.Height * pictureScale;
        Place(still, pictureX, pictureY, pw, ph);
        double x = pictureX + boxX * pictureScale, y = pictureY + boxY * pictureScale, w = boxW * pictureScale, h = boxH * pictureScale;
        Place(shade[0], pictureX, pictureY, pw, y - pictureY);
        Place(shade[1], pictureX, y + h, pw, pictureY + ph - y - h);
        Place(shade[2], pictureX, y, x - pictureX, h);
        Place(shade[3], x + w, y, pictureX + pw - x - w, h);
        Place(box, x - 1, y - 1, w + 2, h + 2);
        Place(grips["move"], x, y, w, h);
        Center(grips["top-left"], x, y); Center(grips["top-right"], x + w, y);
        Center(grips["bottom-left"], x, y + h); Center(grips["bottom-right"], x + w, y + h);
        Center(grips["top"], x + w / 2, y); Center(grips["bottom"], x + w / 2, y + h);
        Center(grips["left"], x, y + h / 2); Center(grips["right"], x + w, y + h / 2);
        var kept = LiveCrop();
        sizeTag.Text = kept == null ? "Whole picture" : kept.ToString();
        Canvas.SetLeft(sizeChip, x + 8); Canvas.SetTop(sizeChip, y + 8);
    }
    static void Place(FrameworkElement e, double x, double y, double w, double h) {
        Canvas.SetLeft(e, x); Canvas.SetTop(e, y); e.Width = Math.Max(0, w); e.Height = Math.Max(0, h);
    }
    static void Center(FrameworkElement e, double x, double y) { Canvas.SetLeft(e, x - e.Width / 2); Canvas.SetTop(e, y - e.Height / 2); }

    void StartCrop() {
        if (info == null || open == null) return;
        if (cropping) { EndCrop(true); return; }
        cropping = true;
        cropBefore = crop;
        if (player != null) player.Set("pause", true);
        if (crop != null) { boxX = crop.X; boxY = crop.Y; boxW = crop.Width; boxH = crop.Height; }
        else { boxX = 0; boxY = 0; boxW = info.Width; boxH = info.Height; }
        still.Source = null;
        Find<Border>("PlayerHost").Visibility = Visibility.Hidden;    // takes the player's own window off the screen
        Find<Canvas>("CropLayer").Visibility = Visibility.Visible;
        Find<Button>("Crop").Visibility = Visibility.Collapsed;
        Find<Button>("CropReset").Visibility = Find<Button>("CropDone").Visibility = Visibility.Visible;
        Find<Canvas>("CropLayer").UpdateLayout();
        LoadStill();
        PaintCrop();
        PaintDiscordNote();
    }

    void EndCrop(bool keep) {
        if (!cropping) return;
        crop = keep ? LiveCrop() : cropBefore;
        cropping = drawing = false;
        stillLater.Stop(); stillWork.Cancel();
        Find<Canvas>("CropLayer").Visibility = Visibility.Collapsed;
        Find<Border>("PlayerHost").Visibility = Visibility.Visible;
        Find<Button>("Crop").Visibility = Visibility.Visible;
        Find<Button>("CropReset").Visibility = Find<Button>("CropDone").Visibility = Visibility.Collapsed;
        ShowCrop();
        EditsChanged();
    }

    // A new clip starts uncropped, in its own shape.
    void ResetCrop() {
        if (cropping) EndCrop(false);
        crop = null; frame = null;
        ShowCrop();
    }

    // The player's own window takes the shape's place, and mpv fills what the picture leaves of it with black.
    void FitPlayer() {
        var area = Find<Border>("PlayerHost"); var video = area.Child as VideoHost;
        if (video == null) return;
        double scale = frame == null ? 0 : Math.Min(area.ActualWidth / frame.Width, area.ActualHeight / frame.Height);
        video.Width = frame == null ? double.NaN : frame.Width * scale;
        video.Height = frame == null ? double.NaN : frame.Height * scale;
        if (player != null) player.Set("background-color", frame == null ? "#13181B" : "#000000");
    }

    void ShowCrop() {
        Find<ComboBox>("Shape").SelectedIndex = Array.IndexOf(PictureFrame.All, frame) + 1;
        FitPlayer();
        Find<TextBlock>("CropText").Text = crop == null ? "Crop" : crop.ToString();
        Find<Button>("Crop").ToolTip = crop == null ? "Crop the picture (C)" : "Change the crop (C). Exports keep only this part.";
        if (player != null) player.Set("video-crop", crop == null ? "0x0+0+0" : string.Format("{0}x{1}+{2}+{3}", crop.Width, crop.Height, crop.X, crop.Y));
        if (info != null) PaintDiscordNote();
    }

    // Grabs the current moment as a picture. Each request gets its own file, so a slow one can't overwrite a newer one.
    void LoadStill() {
        if (!cropping || open == null) return;
        stillWork.Cancel(); stillWork = new CancellationTokenSource();
        var token = stillWork.Token;
        string source = open.Path, target = Path.Combine(Path.GetTempPath(), "clipper-still-" + Guid.NewGuid().ToString("N") + ".jpg");
        double at = Math.Max(0, Math.Min(info.Duration - 0.05, position));
        var ui = TaskScheduler.FromCurrentSynchronizationContext();
        Task.Run(() => Media.Still(source, at, target, token)).ContinueWith(t => {
            try {
                if (t.Status != TaskStatus.RanToCompletion || token.IsCancellationRequested || !cropping || !File.Exists(target)) return;
                var picture = new BitmapImage();
                picture.BeginInit();
                picture.CacheOption = BitmapCacheOption.OnLoad;          // read it all now, so the file can go
                picture.CreateOptions = BitmapCreateOptions.IgnoreImageCache;
                picture.DecodePixelWidth = Math.Min(info.Width, 1920);
                picture.UriSource = new Uri(target);
                picture.EndInit();
                still.Source = picture;
                stillsShown++;
                PaintCrop();
            } catch (Exception) {
            } finally { try { File.Delete(target); } catch { } }
        }, ui);
    }

    // The timeline moved while the box is out: show that moment, once the dragging settles.
    void CropFollowTime() { if (cropping) { stillLater.Stop(); stillLater.Start(); } }
}
