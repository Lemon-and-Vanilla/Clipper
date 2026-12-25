// Everything that touches clip files: reading their details, trimming, mixing and fitting them to Discord's limit.
// The work is done by ffmpeg.exe and ffprobe.exe, which sit next to this program.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

public class Track { public int Index; public string Title; public double Volume = 1; public bool Muted; public double Level { get { return Muted ? 0 : Volume; } } }

public class MediaInfo {
    public double Duration;
    public int Width, Height;
    public long Bytes;
    public List<Track> Tracks = new List<Track>();
    public List<double> Keyframes = new List<double>();
    // Our own clips start with a ready-made mix. The editor makes a new mix from the separate tracks instead.
    public bool HasMix { get { return Tracks.Count > 1 && Tracks[0].Title == "Full mix"; } }
    public IEnumerable<Track> Parts { get { return HasMix ? Tracks.Skip(1) : Tracks; } }
}

// Part of the picture to keep, in the clip's own pixels. Always even numbers, which the encoders need.
public class Crop {
    public int X, Y, Width, Height;
    public const int Smallest = 64;
    // Keeps the box inside the picture and at least the smallest size. Null when it covers the whole picture.
    public static Crop Fit(double x, double y, double width, double height, int pictureWidth, int pictureHeight) {
        int w = Even(Math.Min(pictureWidth, Math.Max(Smallest, width))), h = Even(Math.Min(pictureHeight, Math.Max(Smallest, height)));
        int left = Even(Math.Max(0, Math.Min(pictureWidth - w, x))), top = Even(Math.Max(0, Math.Min(pictureHeight - h, y)));
        if (w >= pictureWidth - 1 && h >= pictureHeight - 1) return null;
        return new Crop { X = left, Y = top, Width = w, Height = h };
    }
    static int Even(double v) { return (int)Math.Floor(v / 2) * 2; }
    public override string ToString() { return Width + " × " + Height; }
}

// A frame of a fixed shape that the whole picture is fitted into, with black bars where it doesn't reach.
public class PictureFrame {
    public string Key, Name;                  // the key is what edits.json remembers
    public int Width, Height;
    public static readonly PictureFrame[] All = {
        new PictureFrame { Key = "9:16", Name = "Phone (9:16)", Width = 1080, Height = 1920 },
        new PictureFrame { Key = "1:1", Name = "Square (1:1)", Width = 1080, Height = 1080 } };
    public static PictureFrame Of(string key) { return All.FirstOrDefault(f => f.Key == key); }
    public string Filter { get { return string.Format("scale={0}:{1}:force_original_aspect_ratio=decrease:force_divisible_by=2:flags=lanczos,pad={0}:{1}:-1:-1:color=black,setsar=1", Width, Height); } }
}

public class Edit {
    public double Start, End;
    public bool Exact;                        // cut on the precise frame, which needs the picture to be re-encoded
    public Crop Crop;                         // null keeps the whole picture
    public PictureFrame Frame;                // null keeps the picture's own shape
    public bool Redraws { get { return Exact || Crop != null || Frame != null; } }
    public double Length { get { return End - Start; } }
    public int Width(MediaInfo info) { return Frame != null ? Frame.Width : Crop != null ? Crop.Width : info.Width; }
    public int Height(MediaInfo info) { return Frame != null ? Frame.Height : Crop != null ? Crop.Height : info.Height; }
}

public static class Media {
    public static readonly string Folder = AppDomain.CurrentDomain.BaseDirectory;
    static readonly CultureInfo Inv = CultureInfo.InvariantCulture;
    static string N(double v) { return v.ToString("0.######", Inv); }

    public static string Quote(string arg) { return "\"" + arg.Replace("\"", "\\\"") + "\""; }

    public static string Run(string program, string args, Action<string> onError = null, CancellationToken cancel = default(CancellationToken)) {
        var info = new ProcessStartInfo(Path.Combine(Folder, program), args) {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8 };
        using (var p = Process.Start(info)) {
            try { p.PriorityClass = ProcessPriorityClass.BelowNormal; } catch { }
            var errors = new StringBuilder();
            p.ErrorDataReceived += (s, e) => { if (e.Data == null) return; lock (errors) errors.AppendLine(e.Data); if (onError != null) onError(e.Data); };
            p.BeginErrorReadLine();
            using (cancel.Register(() => { try { p.Kill(); } catch { } })) {
                string output = p.StandardOutput.ReadToEnd();
                p.WaitForExit();
                cancel.ThrowIfCancellationRequested();
                if (p.ExitCode != 0) {
                    string last; lock (errors) last = errors.ToString().Trim().Split('\n').LastOrDefault();
                    throw new Exception(string.IsNullOrWhiteSpace(last) ? program + " failed" : last.Trim());
                }
                return output;
            }
        }
    }

    public static MediaInfo Read(string path) {
        var json = (IDictionary<string, object>)new JavaScriptSerializer { MaxJsonLength = int.MaxValue }.DeserializeObject(
            Run("ffprobe.exe", "-v error -show_streams -show_format -of json " + Quote(path)));
        var info = new MediaInfo { Bytes = new FileInfo(path).Length };
        var format = (IDictionary<string, object>)json["format"];
        if (format.ContainsKey("duration")) info.Duration = double.Parse((string)format["duration"], Inv);
        foreach (IDictionary<string, object> s in (IEnumerable)json["streams"]) {
            if ((string)s["codec_type"] == "video" && info.Width == 0) {
                info.Width = Convert.ToInt32(s["width"]); info.Height = Convert.ToInt32(s["height"]);
                if (s.ContainsKey("duration")) info.Duration = double.Parse((string)s["duration"], Inv);
            } else if ((string)s["codec_type"] == "audio") {
                object tags, title = null;
                if (s.TryGetValue("tags", out tags)) ((IDictionary<string, object>)tags).TryGetValue("handler_name", out title);
                string name = title as string;
                if (string.IsNullOrEmpty(name) || name == "SoundHandler") name = info.Tracks.Count == 0 ? "Sound" : "Sound " + (info.Tracks.Count + 1);
                info.Tracks.Add(new Track { Index = info.Tracks.Count, Title = name });
            }
        }
        if (info.Width == 0) throw new Exception("This file has no picture.");
        var indexed = Mp4.Keyframes(path);
        if (indexed != null) { info.Keyframes = indexed; return info; }
        foreach (var line in Run("ffprobe.exe", "-v error -select_streams v:0 -show_entries packet=pts_time,flags -of csv=p=0 " + Quote(path)).Split('\n')) {
            var part = line.Trim().Split(',');
            double t;
            if (part.Length >= 2 && part[1].StartsWith("K") && double.TryParse(part[0], NumberStyles.Float, Inv, out t)) info.Keyframes.Add(t);
        }
        info.Keyframes.Sort();
        return info;
    }

    // Where a fast trim really starts: the last keyframe at or before the chosen point.
    public static double FastStart(MediaInfo info, double start) {
        double at = 0;
        foreach (var k in info.Keyframes) if (k <= start + 0.008) at = k;
        return at;
    }

    // One filter that applies each track's volume and adds them up. The same one is used for live playback and for
    // saving, so what you hear is what you get. Inputs are named by `input`, the result is [name].
    public static string MixFilter(IEnumerable<Track> parts, Func<Track, string> input, string name) {
        var on = parts.Where(t => t.Level > 0).ToList();
        if (on.Count == 0) return null;
        var f = new StringBuilder();
        for (int i = 0; i < on.Count; i++) f.Append(input(on[i])).Append("volume=").Append(N(on[i].Level)).Append("[m").Append(i).Append("];");
        for (int i = 0; i < on.Count; i++) f.Append("[m").Append(i).Append("]");
        f.Append("amix=inputs=").Append(on.Count).Append(":normalize=0:duration=longest,alimiter=limit=0.95:level=0[").Append(name).Append("]");
        return f.ToString();
    }

    // The first video encoder that works on this PC: NVIDIA's, AMD's, or the one built into Windows, which every PC has.
    public static string Encoder;
    static readonly object choosing = new object();
    static string FindEncoder() {
        lock (choosing) {
            foreach (var name in new[] { "h264_nvenc", "h264_amf", "h264_mf" }) {
                if (Encoder != null) break;
                try { Run("ffmpeg.exe", "-v error -nostdin -f lavfi -i color=s=640x360:r=60:d=0.2 -c:v " + name + " -pix_fmt nv12 -f null -"); Encoder = name; } catch { }
            }
            if (Encoder == null) throw new Exception("This PC has no video encoder that works. Updating the graphics driver may help. Fast trim still works.");
            return Encoder;
        }
    }
    public static string EncoderArguments(double mbps) {
        string name = FindEncoder(), extra = name == "h264_nvenc" ? "-preset p5 -rc vbr -bf 2" : name == "h264_amf" ? "-quality quality -rc vbr_peak -bf 0" : "-rate_control pc_vbr -bf 0";
        return string.Format(Inv, "-c:v {3} {4} -b:v {0:0.##}M -maxrate {1:0.##}M -bufsize {2:0.##}M -g 60 -pix_fmt nv12", mbps, mbps * 1.3, mbps * 2, name, extra);
    }

    public class Plan { public double VideoMbps; public int Height; public bool Reencode; public Crop Crop; public PictureFrame Frame; }
    // The bit rate that looks as good as the original for a picture this size, at most 40 Mbps.
    public static double FullMbps(int width, int height) { return Math.Min(40, width * height * 14.5 / 1e6); }

    // Keeps the picture untouched if it fits. Otherwise picks a bit rate that does, and a picture size that still
    // looks good at that rate.
    public static Plan PlanForSize(MediaInfo info, Edit edit, double limitMb) {
        double start = edit.Exact ? edit.Start : FastStart(info, edit.Start), length = Math.Max(0.1, edit.End - start);
        double audioBits = 192000 * length, limitBits = limitMb * 1e6 * 8 * 0.95;       // Discord counts in millions
        double sourceBits = info.Bytes * 8.0 * length / Math.Max(0.1, info.Duration);    // includes the extra tracks: safely high
        int width = edit.Width(info), height = edit.Height(info);
        var plan = new Plan { Height = height, Crop = edit.Crop, Frame = edit.Frame };
        if (!edit.Redraws && sourceBits + audioBits <= limitBits) return plan;
        plan.Reencode = true;
        double fits = (limitBits - audioBits) / length / 1e6, wants = FullMbps(width, height);
        plan.VideoMbps = Math.Max(0.4, Math.Min(fits * 0.92, wants));
        // About 0.06 bits per pixel keeps 60 fps game footage clean enough.
        double pixels = plan.VideoMbps * 1e6 / 60 / 0.06, scale = Math.Min(1, Math.Sqrt(pixels / ((double)width * height)));
        foreach (int h in new[] { 1440, 1080, 900, 720, 540, 480, 360 })
            if (h < height && (double)h / height >= scale * 0.95) plan.Height = h;
        if (scale > 0.9) plan.Height = height;
        return plan;
    }

    // forDiscord: one sound track and a size limit. Otherwise every track is kept next to the new mix.
    public static void Export(string source, string target, MediaInfo info, Edit edit, bool forDiscord, double limitMb, Action<double> progress, CancellationToken cancel) {
        var plan = forDiscord ? PlanForSize(info, edit, limitMb) :
            new Plan { Height = edit.Height(info), Reencode = edit.Redraws, VideoMbps = FullMbps(edit.Width(info), edit.Height(info)), Crop = edit.Crop, Frame = edit.Frame };
        double start = edit.Exact || plan.Reencode ? edit.Start : FastStart(info, edit.Start);
        string partial = target + ".partial";
        for (int attempt = 0; ; attempt++) {
            try {
                Run("ffmpeg.exe", BuildArguments(source, partial, info, start, edit.End - start, plan, forDiscord), line => {
                    if (progress == null || !line.StartsWith("out_time_us=")) return;
                    double us;
                    if (double.TryParse(line.Substring(12), NumberStyles.Float, Inv, out us)) progress(Math.Max(0, Math.Min(1, us / 1e6 / (edit.End - start))));
                }, cancel);
                // Encoders don't hit a size exactly. If it came out too big, aim lower and try once more.
                long size = new FileInfo(partial).Length;
                if (forDiscord && size > limitMb * 1e6 && attempt < 2) {
                    if (!plan.Reencode) { plan = PlanForSize(info, new Edit { Start = start, End = edit.End, Exact = true, Crop = edit.Crop, Frame = edit.Frame }, limitMb); }
                    else plan.VideoMbps *= limitMb * 1e6 / size * 0.93;
                    continue;
                }
                if (forDiscord && size > limitMb * 1e6)
                    throw new Exception(string.Format(Inv, "It's still too big for Discord ({0:0.0} MB, the limit is {1:0.#} MB). Trim it shorter and try again.", size / 1e6, limitMb));
                if (File.Exists(target)) File.Delete(target);
                File.Move(partial, target);
                return;
            } catch { try { File.Delete(partial); } catch { } throw; }
        }
    }

    public static string BuildArguments(string source, string target, MediaInfo info, double start, double length, Plan plan, bool oneTrack) {
        var a = new StringBuilder("-y -v error -nostdin -progress pipe:2 ");
        // A hair past the keyframe, so rounding can't send the cut back a whole second.
        if (start > 0) a.Append("-ss ").Append(N(start + (plan.Reencode ? 0 : 0.00001))).Append(' ');
        a.Append("-i ").Append(Quote(source)).Append(" -t ").Append(N(length)).Append(' ');
        string mix = MixFilter(info.Parts, t => "[0:a:" + t.Index + "]", "mix");
        if (mix != null) a.Append("-filter_complex ").Append(Quote(mix)).Append(' ');
        a.Append("-map 0:v:0 ");
        if (mix != null) a.Append("-map [mix] ");
        if (!oneTrack && info.HasMix) foreach (var t in info.Parts) a.Append("-map 0:a:").Append(t.Index).Append(' ');
        if (plan.Reencode) {
            var filters = new List<string>();
            var crop = plan.Crop;
            if (crop != null) filters.Add(string.Format(Inv, "crop={0}:{1}:{2}:{3}", crop.Width, crop.Height, crop.X, crop.Y));
            if (plan.Frame != null) filters.Add(plan.Frame.Filter);
            if (plan.Height != (plan.Frame != null ? plan.Frame.Height : crop != null ? crop.Height : info.Height)) filters.Add("scale=-2:" + plan.Height + ":flags=lanczos");
            if (filters.Count > 0) a.Append("-vf ").Append(string.Join(",", filters)).Append(' ');
            a.Append(EncoderArguments(plan.VideoMbps)).Append(" -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 ");
        } else a.Append("-c:v copy ");
        if (mix != null) a.Append("-c:a:0 aac -b:a:0 192k -metadata:s:a:0 handler_name=").Append(Quote(oneTrack ? "Sound" : "Full mix")).Append(" -disposition:a:0 default ");
        if (!oneTrack && info.HasMix) {
            int n = mix != null ? 1 : 0;
            foreach (var t in info.Parts) { a.Append("-c:a:" + n + " copy -disposition:a:" + n + (n == 0 ? " default " : " 0 ")); n++; }
        }
        a.Append("-map_metadata 0 -movflags +faststart -f mp4 ").Append(Quote(target));
        return a.ToString();
    }

    // The loudest moment in each 20 ms of one sound track, from 0 to 1, for drawing its waveform.
    public static float[] Peaks(string source, int track, CancellationToken cancel) {
        const int slice = 160;                                     // at 8,000 samples a second
        var start = new ProcessStartInfo(Path.Combine(Folder, "ffmpeg.exe"), "-v quiet -nostdin -i " + Quote(source) + " -map 0:a:" + track + " -ac 1 -ar 8000 -f s16le -") { UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true };
        var peaks = new List<float>();
        using (var p = Process.Start(start)) using (cancel.Register(() => { try { p.Kill(); } catch { } })) {
            var b = new byte[slice * 2];                           // a slice at a time: an hour is too much to hold for every track
            var sound = new BufferedStream(p.StandardOutput.BaseStream, 1 << 16);
            for (int got = b.Length; got == b.Length;) {
                got = 0;
                for (int r; got < b.Length && (r = sound.Read(b, got, b.Length - got)) > 0;) got += r;
                if (got < 2) break;
                int top = 0;
                for (int i = 0; i + 1 < got; i += 2) top = Math.Max(top, Math.Abs((int)BitConverter.ToInt16(b, i)));
                peaks.Add(top / 32768f);
            }
            p.WaitForExit();
            cancel.ThrowIfCancellationRequested();
        }
        return peaks.ToArray();
    }

    // One full-size picture from the clip, for drawing the crop box on.
    public static void Still(string source, double at, string target, CancellationToken cancel) {
        Run("ffmpeg.exe", "-y -v error -nostdin -ss " + N(at) + " -i " + Quote(source) + " -frames:v 1 -an -q:v 3 -update 1 " + Quote(target), null, cancel);
    }

    // Returns the clip's length in seconds.
    // An edited clip's picture starts at its trim and is cropped and framed, padded to the cards' 16:9 with Lumen's surface-1.
    public static double Thumbnail(string source, string target, double at = 0.5, Crop crop = null, PictureFrame frame = null) {
        double length = 0;
        string look = crop == null && frame == null ? "scale=480:-2" :
            (crop == null ? "" : string.Format(Inv, "crop={0}:{1}:{2}:{3},", crop.Width, crop.Height, crop.X, crop.Y)) + (frame == null ? "" : frame.Filter + ",") +
            "scale=480:270:force_original_aspect_ratio=decrease,pad=480:270:(ow-iw)/2:(oh-ih)/2:color=0x13181B";
        Run("ffmpeg.exe", "-y -v info -nostdin -hide_banner -ss " + N(at) + " -i " + Quote(source) + " -frames:v 1 -an -vf " + look + " -q:v 4 -update 1 " + Quote(target), line => {
            int at = line.IndexOf("Duration: ");
            TimeSpan t;
            if (at >= 0 && length == 0 && TimeSpan.TryParse(line.Substring(at + 10, 11), Inv, out t)) length = t.TotalSeconds;
        });
        return length;
    }
}
