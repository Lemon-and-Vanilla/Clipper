// One sound track on the timeline. The kept part is drawn brighter, and the bars follow the track's volume.
using System;
using System.Windows;
using System.Windows.Media;

public class Wave : FrameworkElement {
    public Track Track;
    public static string ColorOf(Track t) {
        return t.Title == "Microphone" ? "track-mic" : t.Title == "Voice chat" ? "track-voice" : t.Title == "Everything else" ? "track-other" : "track-game";
    }
    public float[] Peaks;                                          // loudest sample in each slice, 0 to 1
    public double From, To = 1;                                    // the kept part, as a share of the clip

    protected override void OnRender(DrawingContext d) {
        double w = ActualWidth, h = ActualHeight;
        if (w < 1) return;
        bool off = Track.Level == 0;
        d.DrawRoundedRectangle(LibraryWindow.Color("surface-2"), null, new Rect(0, 0, w, h), 4, 4);
        d.DrawRoundedRectangle(LibraryWindow.Color(off ? "surface-3" : ColorOf(Track)), null, new Rect(From * w, 0, Math.Max(0, (To - From) * w), h), 4, 4);
        if (Peaks == null || Peaks.Length == 0) return;
        StreamGeometry kept = new StreamGeometry(), cut = new StreamGeometry();
        using (var k = kept.Open()) using (var c = cut.Open()) {
            for (double x = 1; x < w - 2; x += 3) {
                int a = (int)(x / w * Peaks.Length), b = Math.Min(Peaks.Length, Math.Max(a + 1, (int)((x + 3) / w * Peaks.Length)));
                float peak = 0;
                for (int i = a; i < b; i++) peak = Math.Max(peak, Peaks[i]);
                // -60 dB to 0 dB over the height, so quiet game sound is still visible
                double loud = peak * (off ? 1 : Track.Level);
                double half = loud <= 0.001 ? 0.5 : Math.Min(1, (20 * Math.Log10(loud) + 60) / 60) * (h / 2 - 4) + 0.5;
                var g = x / w >= From && x / w <= To ? k : c;
                g.BeginFigure(new Point(x, h / 2 - half), true, true);
                g.LineTo(new Point(x + 2, h / 2 - half), false, false); g.LineTo(new Point(x + 2, h / 2 + half), false, false); g.LineTo(new Point(x, h / 2 + half), false, false);
            }
        }
        d.DrawGeometry(LibraryWindow.Color(off ? "border-strong" : ColorOf(Track) + "-bright"), null, kept);
        d.DrawGeometry(LibraryWindow.Color("border-strong"), null, cut);
    }
}
