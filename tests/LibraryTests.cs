// Checks trimming, mixing and size fitting on a real clip. Usage: librarytests.exe <clip with five tracks> <work folder> [encoder]
using System;
using System.IO;
using System.Linq;
using System.Threading;

static class LibraryTests {
    static int failed, passed;
    static void Check(bool good, string what) { if (good) passed++; else { failed++; Console.WriteLine("FAILED " + what); } }
    static int Main(string[] args) {
        string clip = args[0], work = args[1];
        if (args.Length > 2) Media.Encoder = args[2];
        Directory.CreateDirectory(work);
        var info = Media.Read(clip);
        Check(info.HasMix && info.Parts.Count() == 4, "five tracks with a mix: " + string.Join(", ", info.Tracks.Select(t => t.Title)));
        Check(info.Keyframes.Count >= (int)info.Duration - 1 && info.Keyframes[0] == 0, "a keyframe every second");
        Check(Media.FastStart(info, 2.7) == 2 && Media.FastStart(info, 3) == 3 && Media.FastStart(info, 0.2) == 0, "fast trim starts on a keyframe");
        var none = CancellationToken.None;
        Func<string, string> at = n => Path.Combine(work, n);

        // Fast: picture copied, lands on the keyframe, all tracks kept
        string o = at("fast copy's [1] 100%.mp4");
        var watch = System.Diagnostics.Stopwatch.StartNew();
        Media.Export(clip, o, info, new Edit { Start = 2.4, End = 7.5 }, false, 0, null, none);
        var r = Media.Read(o);
        Check(Math.Abs(r.Duration - 5.5) < 0.04 && r.Tracks.Count == 5 && r.Width == info.Width && r.HasMix, "fast: " + r.Duration + " s, " + r.Tracks.Count + " tracks, in " + watch.ElapsedMilliseconds + " ms");
        Check(Frame(clip, 3.008) == Frame(o, 1.008), "fast: same picture, no quality loss");

        // Exact: starts on the asked frame
        o = at("exact.mp4");
        Media.Export(clip, o, info, new Edit { Start = 2.4, End = 7.5, Exact = true }, false, 0, null, none);
        r = Media.Read(o);
        Check(Math.Abs(r.Duration - 5.1) < 0.04 && r.Tracks.Count == 5, "exact: " + r.Duration + " s");

        // Discord: one track, untouched picture when it fits
        double seen = 0;
        o = at("nitro.mp4");
        Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration }, true, 1000, p => seen = p, none);
        r = Media.Read(o);
        Check(r.Tracks.Count == 1 && r.Height == info.Height && Frame(clip, 4.008) == Frame(o, 4.008), "nitro: untouched picture, one track");
        Check(seen > 0, "reports progress");

        // Discord: tight limits
        foreach (double limit in new[] { 20.0, 8, 3 }) {
            o = at("limit" + limit + ".mp4");
            Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration }, true, limit, null, none);
            r = Media.Read(o);
            Check(r.Bytes <= limit * 1e6 && r.Bytes > limit * 1e6 * (info.Bytes > limit * 1.3e6 ? 0.6 : 0) && Math.Abs(r.Duration - info.Duration) < 0.05,
                  string.Format("limit {0} MB: {1:0.0} MB, {2}x{3}", limit, r.Bytes / 1e6, r.Width, r.Height));
            Console.WriteLine("  {0} MB limit -> {1:0.0} MB at {2}x{3}", limit, r.Bytes / 1e6, r.Width, r.Height);
        }

        // Volumes: the game's tone must follow its slider, and muting must remove it
        double full = Loudness(clip, 1);
        foreach (var t in info.Parts) t.Muted = t.Title != "Game";
        info.Parts.First().Volume = 0.5;
        o = at("half.mp4");
        Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration }, true, 1000, null, none);
        Check(Math.Abs(Loudness(o, 0) - (full - 6)) < 0.7, string.Format("half volume: {0:0.0} dB, was {1:0.0}", Loudness(o, 0), full));
        foreach (var t in info.Parts) t.Muted = true;
        o = at("silent.mp4");
        Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration }, true, 1000, null, none);
        Check(Media.Read(o).Tracks.Count == 0, "everything muted: no sound track");

        // Cancel and failure leave nothing behind
        o = at("cancelled.mp4");
        var cancel = new CancellationTokenSource(150);
        try { Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration, Exact = true }, false, 0, null, cancel.Token); Check(false, "cancel"); }
        catch (OperationCanceledException) { passed++; }
        Check(!Directory.GetFiles(work, "cancelled*").Any(), "cancel cleans up");
        Check(Media.Thumbnail(clip, at("thumb.jpg")) > 5 && new FileInfo(at("thumb.jpg")).Length > 1000, "thumbnail");
        Console.WriteLine(passed + " passed, " + failed + " failed");
        return failed == 0 ? 0 : 1;
    }
    static string Frame(string path, double at) {
        return Media.Run("ffmpeg.exe", "-v error -ss " + at.ToString(System.Globalization.CultureInfo.InvariantCulture) + " -i " + Media.Quote(path) + " -map 0:v -frames:v 1 -f md5 -");
    }
    static double Loudness(string path, int track) {
        double peak = -99;
        Media.Run("ffmpeg.exe", "-v info -nostats -i " + Media.Quote(path) + " -map 0:a:" + track + " -af volumedetect -f null -", l => {
            int at = l.IndexOf("max_volume:"); if (at >= 0) peak = double.Parse(l.Substring(at + 11).Replace("dB", "").Trim(), System.Globalization.CultureInfo.InvariantCulture); });
        return peak;
    }
}
