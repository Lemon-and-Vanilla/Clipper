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

        // The keyframes from the file's index are the ones ffprobe finds: in a clip, a copy that starts mid-way, and one with B-frames.
        o = at("bframes.mp4");
        Media.Run("ffmpeg.exe", "-y -v error -i " + Media.Quote(clip) + " -map 0:v:0 -c:v h264_nvenc -bf 2 -g 45 -movflags +faststart -f mp4 " + Media.Quote(o));
        foreach (var file in new[] { clip, at("fast copy's [1] 100%.mp4"), o }) {
            var probed = Media.Run("ffprobe.exe", "-v error -select_streams v:0 -show_entries packet=pts_time,flags -of csv=p=0 " + Media.Quote(file)).Split('\n').Select(l => l.Trim().Split(','))
                .Where(p => p.Length > 1 && p[1].StartsWith("K")).Select(p => double.Parse(p[0], System.Globalization.CultureInfo.InvariantCulture)).OrderBy(t => t).ToList();
            var indexed = Mp4.Keyframes(file);
            Check(indexed != null && indexed.Count == probed.Count && indexed.Zip(probed, (a, b) => Math.Abs(a - b)).Max() < 0.001, "keyframes from the index of " + Path.GetFileName(file) + ": " + (indexed == null ? "none" : indexed.Count + " of " + probed.Count));
        }
        // Cut off by a crash: the index at its start covers the first second only, so it must not be believed.
        Media.Run("ffmpeg.exe", "-y -v error -i " + Media.Quote(clip) + " -map 0 -c copy -movflags +hybrid_fragmented+frag_keyframe -f mp4 " + Media.Quote(at("hybrid.mp4")));
        Check(Mp4.Keyframes(at("hybrid.mp4")) != null, "a finished recording has a full index");
        Media.Run("ffmpeg.exe", "-y -v error -i " + Media.Quote(clip) + " -map 0 -c copy -movflags +frag_keyframe -f mp4 " + Media.Quote(at("cut.mp4")));
        using (var f = new FileStream(at("cut.mp4"), FileMode.Open)) f.SetLength(f.Length * 3 / 4);
        var cutInfo = Media.Read(at("cut.mp4"));
        Check(Mp4.Keyframes(at("cut.mp4")) == null && cutInfo.Keyframes.Count > info.Keyframes.Count / 2, "a cut-off recording still finds its keyframes: " + cutInfo.Keyframes.Count);
        File.WriteAllText(at("junk.mp4"), "this is not a video at all, only some words");
        Check(Mp4.Keyframes(at("junk.mp4")) == null, "a file that isn't an MP4 has no index");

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

        // Crop: the saved copy is exactly the kept part, and still fits Discord's limit
        var square = Crop.Fit(info.Width / 2 - info.Height / 2 + 1, 0, info.Height, info.Height, info.Width, info.Height);
        Check(square != null && square.X % 2 == 0 && square.Width == info.Height - info.Height % 2, "crop box is kept even and inside the picture: " + square);
        Check(Crop.Fit(-50, -50, info.Width + 100, info.Height + 100, info.Width, info.Height) == null, "a crop of the whole picture is no crop");
        Check(Crop.Fit(10, 10, 5, 5, info.Width, info.Height).Width == Crop.Smallest, "a crop can't get smaller than " + Crop.Smallest + " pixels");
        var thin = Crop.Fit(0, 0, 10, 100, 40, 300);
        Check(thin != null && thin.Width <= 40 && thin.Height == 100, "on a picture narrower than the smallest crop, the crop still fits: " + thin);
        o = at("cropped.mp4");
        Media.Export(clip, o, info, new Edit { Start = 1, End = 4, Crop = square }, false, 0, null, none);
        r = Media.Read(o);
        Check(r.Width == square.Width && r.Height == square.Height && r.Tracks.Count == 5 && Math.Abs(r.Duration - 3) < 0.05, "crop: " + r.Width + "x" + r.Height + ", " + r.Tracks.Count + " tracks, " + r.Duration + " s");
        double same = Differ(Tiles(o, 1.5, null, work), Tiles(clip, 2.5, square, work)), other = Differ(Tiles(o, 1.5, null, work), Tiles(clip, 2.5, new Crop { X = 0, Y = 0, Width = square.Height / 2, Height = square.Height }, work));
        Check(same < 8 && same < other, string.Format("crop: the kept part is the part asked for (differs by {0:0.0}, from another part by {1:0.0})", same, other));
        o = at("cropped-discord.mp4");
        Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration, Crop = square }, true, 8, null, none);
        r = Media.Read(o);
        Check(r.Bytes <= 8e6 && r.Tracks.Count == 1 && r.Width == r.Height && r.Height <= square.Height, string.Format("crop for an 8 MB limit: {0:0.0} MB at {1}x{2}", r.Bytes / 1e6, r.Width, r.Height));

        // Shape: the whole picture in the middle of a phone or square frame, black above and below, with or without a crop
        var phone = PictureFrame.Of("9:16");
        o = at("phone.mp4");
        Media.Export(clip, o, info, new Edit { Start = 1, End = 4, Frame = phone }, false, 0, null, none);
        r = Media.Read(o);
        Check(r.Width == 1080 && r.Height == 1920 && r.Tracks.Count == 5 && Math.Abs(r.Duration - 3) < 0.05, "phone: " + r.Width + "x" + r.Height + ", " + r.Tracks.Count + " tracks, " + r.Duration + " s");
        int tall = 1080 * info.Height / info.Width / 2 * 2, bar = (1920 - tall) / 2;
        Check(Tiles(o, 1.5, new Crop { X = 0, Y = 0, Width = 1080, Height = bar - 4 }, work).Concat(Tiles(o, 1.5, new Crop { X = 0, Y = 1920 - bar + 4, Width = 1080, Height = bar - 4 }, work)).All(b => b < 3), "phone: black above and below");
        same = Differ(Tiles(o, 1.5, new Crop { X = 0, Y = bar, Width = 1080, Height = tall }, work), Tiles(clip, 2.5, null, work));
        Check(same < 8, string.Format("phone: the whole picture is in the middle (differs by {0:0.0})", same));
        o = at("phone-cropped.mp4");
        Media.Export(clip, o, info, new Edit { Start = 1, End = 4, Crop = square, Frame = phone }, false, 0, null, none);
        r = Media.Read(o);
        same = Differ(Tiles(o, 1.5, new Crop { X = 0, Y = 420, Width = 1080, Height = 1080 }, work), Tiles(clip, 2.5, square, work));
        Check(r.Width == 1080 && r.Height == 1920 && same < 8, string.Format("phone after a square crop: the crop fills the width (differs by {0:0.0})", same));
        o = at("phone-discord.mp4");
        Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration, Frame = phone }, true, 8, null, none);
        r = Media.Read(o);
        Check(r.Bytes <= 8e6 && r.Tracks.Count == 1 && Math.Abs(r.Width * 16.0 / 9 - r.Height) < 4, string.Format("phone for an 8 MB limit: {0:0.0} MB at {1}x{2}", r.Bytes / 1e6, r.Width, r.Height));
        o = at("square.mp4");
        Media.Export(clip, o, info, new Edit { Start = 1, End = 2, Frame = PictureFrame.Of("1:1") }, false, 0, null, none);
        r = Media.Read(o);
        Check(r.Width == 1080 && r.Height == 1080, "square: " + r.Width + "x" + r.Height);
        Check(PictureFrame.Of(null) == null && PictureFrame.Of("a shape from a newer version") == null, "an unknown shape is the picture's own");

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
        foreach (var t in info.Parts) t.Muted = false;
        o = at("too big.mp4");                                     // the sound alone is bigger than this limit
        try { Media.Export(clip, o, info, new Edit { Start = 0, End = info.Duration }, true, 0.05, null, none); Check(false, "too big: refused"); }
        catch (Exception e) { Check(e.Message.Contains("too big"), "too big: refused, " + e.Message); }
        Check(!Directory.GetFiles(work, "too big*").Any(), "too big: nothing left behind");
        Check(Media.Thumbnail(clip, at("thumb.jpg")) > 5 && new FileInfo(at("thumb.jpg")).Length > 1000, "thumbnail");
        Media.Thumbnail(clip, at("thumb-phone.jpg"), 0.5, square, phone);
        var card = Media.Read(at("thumb-phone.jpg"));
        Check(card.Width == 480 && card.Height == 270, "thumbnail of a phone-shaped clip fills its card: " + card.Width + "x" + card.Height);
        Console.WriteLine(passed + " passed, " + failed + " failed");
        return failed == 0 ? 0 : 1;
    }
    static string Frame(string path, double at) {
        return Media.Run("ffmpeg.exe", "-v error -ss " + at.ToString(System.Globalization.CultureInfo.InvariantCulture) + " -i " + Media.Quote(path) + " -map 0:v -frames:v 1 -f md5 -");
    }
    // The picture at one moment as 4x4 grey tiles, optionally cropped first: enough to tell which part of a picture it is.
    static byte[] Tiles(string path, double at, Crop crop, string work) {
        string target = Path.Combine(work, "tiles.pgm");
        string area = crop == null ? "" : string.Format("crop={0}:{1}:{2}:{3},", crop.Width, crop.Height, crop.X, crop.Y);
        Media.Run("ffmpeg.exe", "-y -v error -ss " + at.ToString(System.Globalization.CultureInfo.InvariantCulture) + " -i " + Media.Quote(path) + " -frames:v 1 -vf " + area + "scale=4:4:flags=area,format=gray -update 1 " + Media.Quote(target));
        var bytes = File.ReadAllBytes(target);
        return bytes.Skip(bytes.Length - 16).ToArray();
    }
    static double Differ(byte[] a, byte[] b) { return Enumerable.Range(0, 16).Average(i => Math.Abs(a[i] - b[i])); }
    static double Loudness(string path, int track) {
        double peak = -99;
        Media.Run("ffmpeg.exe", "-v info -nostats -i " + Media.Quote(path) + " -map 0:a:" + track + " -af volumedetect -f null -", l => {
            int at = l.IndexOf("max_volume:"); if (at >= 0) peak = double.Parse(l.Substring(at + 11).Replace("dB", "").Trim(), System.Globalization.CultureInfo.InvariantCulture); });
        return peak;
    }
}
