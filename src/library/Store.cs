// Settings (the same settings.ini the recorder uses), and the list of clips on disk.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

public static class Data {
    // Same rule as the recorder: a file named "portable" next to the program keeps everything in that folder.
    public static readonly string Folder = Find();
    static string Find() {
        if (File.Exists(Path.Combine(Media.Folder, "portable"))) return Media.Folder;
        var f = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Clipper");
        Directory.CreateDirectory(f);
        return f;
    }
}

public class Settings {
    static readonly string FilePath = Path.Combine(Data.Folder, "settings.ini");
    readonly Dictionary<string, string> values = new Dictionary<string, string>();
    public Settings() { Load(); }
    // Read fresh each time, because the tray app can change it too.
    public bool Load() {
        if (!File.Exists(FilePath)) { values.Clear(); return true; }
        string[] lines;
        // Opened so that the tray app can swap the file while it is being read, and kept as it was if that still fails.
        try { using (var s = new FileStream(FilePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) using (var r = new StreamReader(s, Encoding.UTF8)) lines = r.ReadToEnd().Split('\n'); }
        catch (IOException) { return false; }
        values.Clear();
        foreach (var raw in lines) {
            var line = raw.TrimEnd('\r');
            int eq = line.IndexOf('=');
            if (eq > 0 && line[0] != '#') values[line.Substring(0, eq)] = line.Substring(eq + 1);
        }
        return true;
    }
    public string Get(string key, string otherwise) { string v; return values.TryGetValue(key, out v) ? v : otherwise; }
    public double Get(string key, double otherwise) { double v; return double.TryParse(Get(key, ""), NumberStyles.Float, CultureInfo.InvariantCulture, out v) ? v : otherwise; }
    public bool Get(string key, bool otherwise) { return Get(key, otherwise ? "1" : "0") == "1"; }
    public List<string> List(string key) { return Get(key, "").Split(new[] { '|' }, StringSplitOptions.RemoveEmptyEntries).ToList(); }
    public void Set(string key, string value) {
        for (int i = 0; !Load(); i++) { if (i == 10) throw new IOException("settings.ini is busy"); Thread.Sleep(50); }     // never rewrite it from values that weren't read
        values[key] = value.Replace("\r", "").Replace("\n", "");
        var text = new StringBuilder("# Clip recorder settings. Lists are separated by |\n");
        foreach (var v in values) text.Append(v.Key).Append('=').Append(v.Value).Append('\n');
        // A name of its own: the tray app writes settings.ini.tray, so the two can't write one file at once.
        File.WriteAllText(FilePath + ".lib", text.ToString(), new UTF8Encoding(false));
        for (int tries = 1; ; tries++) {
            try { if (File.Exists(FilePath)) File.Replace(FilePath + ".lib", FilePath, null); else File.Move(FilePath + ".lib", FilePath); return; }
            catch (IOException) { if (tries >= 10) throw; System.Threading.Thread.Sleep(50); }     // the tray app has it open for a moment
        }
    }
    public void Set(string key, double value) { Set(key, value.ToString("0.###", CultureInfo.InvariantCulture)); }
    public void Set(string key, bool value) { Set(key, value ? "1" : "0"); }
    public string ClipsFolder {
        get {
            var f = Get("clips_folder", "");
            if (f != "") return f;
            var d = new DriveInfo("D");              // same rule as defaultClips() in src/common/settings.cpp
            return d.DriveType == DriveType.Fixed && d.IsReady && d.TotalSize >= 100L << 30 ? @"D:\Clips" : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "Clips");
        }
    }
}

public class Clip {
    public string Path, Game, Name;
    public DateTime Time;
    public long Bytes;
    public double Seconds;                  // 0 until the thumbnail has been made
    public bool Favorite;
    public string Thumb;
    public ClipEdits Edits;                 // the remembered trim, crop, shape and sound; null for an untouched clip
    // How long it plays: the trimmed length once it has been trimmed.
    public double Length { get { return Edits != null && Edits.End > Edits.Start ? Edits.End - Edits.Start : Seconds; } }
    // Our names repeat the game and date. Show just the date for those, and the name itself once it has been changed.
    public bool Named { get { return !System.Text.RegularExpressions.Regex.IsMatch(Name, @"\d{4}-\d\d-\d\d \d\d-\d\d-\d\d( \(\d+\))?$"); } }
    // Made with Start recording, so usually long. The recorder puts it in the name; a renamed one is just a video with your name.
    public bool Recording { get { return System.Text.RegularExpressions.Regex.IsMatch(Name, @" recording \d{4}-\d\d-\d\d \d\d-\d\d-\d\d( \(\d+\))?$"); } }
    public string About { get { return (Recording ? "Recording · " : "") + When; } }
    public string Day {
        get {
            var day = Time.Date;
            return day == DateTime.Today ? "Today" : day == DateTime.Today.AddDays(-1) ? "Yesterday" : day.Year == DateTime.Today.Year ? Time.ToString("d MMMM") : Time.ToString("d MMMM yyyy");
        }
    }
    public string When { get { return Day + ", " + Time.ToString("t"); } }
    public string Title { get { return Named ? Name : When; } }
}

public static class ClipStore {
    static readonly string ThumbFolder = Path.Combine(Data.Folder, "thumbs"), FavoritesFile = Path.Combine(Data.Folder, "favorites.txt");
    static readonly HashSet<string> favorites = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

    // A save or send that was stopped when the window closed (or the library crashed) can leave a half-made file.
    // This is the only library window, so anything unfinished and not touched for 5 minutes is the leftover of an earlier run.
    public static void SweepUnfinished(string folder) {
        try {
            if (!Directory.Exists(folder)) return;
            foreach (var f in new DirectoryInfo(folder).EnumerateFiles("*.mp4.partial", SearchOption.AllDirectories))
                if (DateTime.Now - f.LastWriteTime > TimeSpan.FromMinutes(10)) try { f.Delete(); } catch { }
            // A long recording cut off by a crash or power cut is kept as far as it got. Windows refuses to rename one that is still being written.
            foreach (var f in new DirectoryInfo(folder).EnumerateFiles("*.mp4.recording", SearchOption.AllDirectories).ToList()) {
                if (f.Length < 16384) continue;                    // nothing in it yet; the recorder removes those
                string to = f.FullName.Substring(0, f.FullName.Length - ".recording".Length), name = to;
                for (int n = 2; File.Exists(name); n++) name = to.Substring(0, to.Length - 4) + " (" + n + ").mp4";
                try { f.MoveTo(name); } catch { }
            }
        } catch (Exception) { }
    }

    public static List<Clip> Scan(string folder) {
        Directory.CreateDirectory(ThumbFolder);
        lock (favorites) if (favorites.Count == 0 && File.Exists(FavoritesFile)) foreach (var l in File.ReadAllLines(FavoritesFile)) if (l != "") favorites.Add(l);
        var thumbs = new Dictionary<string, string>();               // key -> file. The clip's length is part of the file name. Local: scans can overlap.
        foreach (var t in Directory.EnumerateFiles(ThumbFolder, "*.jpg")) { var n = Path.GetFileNameWithoutExtension(t); int dash = n.IndexOf('-'); if (dash > 0) thumbs[n.Substring(0, dash)] = t; }
        var clips = new List<Clip>();
        if (!Directory.Exists(folder)) return clips;
        var root = new DirectoryInfo(folder);
        List<DirectoryInfo> subfolders;
        try { subfolders = root.EnumerateDirectories().ToList(); } catch (Exception) { subfolders = new List<DirectoryInfo>(); }     // one unreadable folder shouldn't empty the library
        foreach (var dir in new[] { root }.Concat(subfolders)) {
            IEnumerable<FileInfo> files;
            try { files = dir.EnumerateFiles("*.mp4").ToList(); } catch (Exception) { continue; }     // no permission: skip it
            foreach (var f in files) {
                var c = new Clip { Path = f.FullName, Name = Path.GetFileNameWithoutExtension(f.Name), Game = dir == root ? "Other" : dir.Name, Time = TimeOf(f), Bytes = f.Length };
                lock (favorites) c.Favorite = favorites.Contains(c.Path);
                c.Edits = EditStore.Get(c.Path);
                string t;
                if (thumbs.TryGetValue(ThumbKey(c, c.Edits), out t)) UseThumb(c, t);
                clips.Add(c);
            }
        }
        return clips.OrderByDescending(c => c.Time).ToList();
    }
    static DateTime TimeOf(FileInfo f) {
        var m = System.Text.RegularExpressions.Regex.Match(f.Name, @"(\d{4}-\d\d-\d\d \d\d-\d\d-\d\d)");
        DateTime t;
        return m.Success && DateTime.TryParseExact(m.Value, "yyyy-MM-dd HH-mm-ss", CultureInfo.InvariantCulture, DateTimeStyles.None, out t) ? t : f.LastWriteTime;
    }
    static string Key(Clip c) {
        using (var sha = SHA1.Create()) return BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(c.Name + "|" + c.Bytes + "|" + c.Time.Ticks))).Replace("-", "").Substring(0, 20);
    }
    // An edited clip's picture shows its trimmed start, crop and shape, so it gets its own file.
    static string ThumbKey(Clip c, ClipEdits edits) { string look = edits == null ? null : edits.Look; return Key(c) + (look == null ? "" : "e" + look); }
    static void UseThumb(Clip c, string file) {
        var n = Path.GetFileNameWithoutExtension(file);
        int ms;
        if (int.TryParse(n.Substring(n.IndexOf('-') + 1), out ms)) c.Seconds = ms / 1000.0;
        c.Thumb = file;
    }
    static readonly HashSet<string> failedThumbs = new HashSet<string>();     // clips ffmpeg couldn't make a picture of, so each card rebuild doesn't try again
    public static void MakeThumb(Clip c) {
        if (c.Thumb != null) return;
        var edits = c.Edits;
        string key = ThumbKey(c, edits);
        lock (failedThumbs) if (failedThumbs.Contains(key)) return;
        string temp = Path.Combine(ThumbFolder, Guid.NewGuid().ToString("N") + ".tmp.jpg");
        double seconds;
        try { seconds = edits == null ? Media.Thumbnail(c.Path, temp) : Media.Thumbnail(c.Path, temp, edits.Start + Math.Min(0.5, Math.Max(0, edits.End - edits.Start) / 2), edits.Crop, PictureFrame.Of(edits.Frame)); }
        catch (Exception) { lock (failedThumbs) failedThumbs.Add(key); try { File.Delete(temp); } catch { } throw; }
        string final = Path.Combine(ThumbFolder, key + "-" + (int)(seconds * 1000) + ".jpg");
        if (File.Exists(final)) File.Delete(temp); else File.Move(temp, final);
        // Pictures of earlier edits of this clip aren't needed any more.
        foreach (var old in Directory.GetFiles(ThumbFolder, Key(c) + "e*.jpg")) if (!old.Equals(final, StringComparison.OrdinalIgnoreCase)) try { File.Delete(old); } catch { }
        UseThumb(c, final);
    }
    public static void SetFavorite(Clip c, bool on) {
        c.Favorite = on;
        lock (favorites) { if (on) favorites.Add(c.Path); else favorites.Remove(c.Path); File.WriteAllLines(FavoritesFile, favorites.OrderBy(x => x)); }
    }
    public static void Rename(Clip c, string name) {
        foreach (var bad in Path.GetInvalidFileNameChars()) name = name.Replace(bad, ' ');
        name = name.Trim().TrimEnd('.');
        if (name == "" || name == c.Name) return;
        string to = Path.Combine(Path.GetDirectoryName(c.Path), name + ".mp4");
        if (File.Exists(to) && !string.Equals(to, c.Path, StringComparison.OrdinalIgnoreCase)) throw new Exception("There is already a clip with that name.");
        bool star = c.Favorite;
        if (star) SetFavorite(c, false);
        try { File.Move(c.Path, to); } catch { if (star) SetFavorite(c, true); throw; }     // a failed rename keeps the star
        try { EditStore.Move(c.Path, to); } catch { }             // the rename itself has happened; at worst the edits are forgotten
        c.Path = to;
        c.Name = name;
        if (star) SetFavorite(c, true);
    }
}

// What was changed in a clip, kept outside the clip so the original file is never touched.
public class ClipEdits {
    public double Start, End;                                 // seconds into the original
    public Crop Crop;
    public string Frame;                                      // a PictureFrame's key; null keeps the picture's own shape
    public Dictionary<string, double> Volume = new Dictionary<string, double>();     // by track name; missing means 100%
    public List<string> Muted = new List<string>();
    // What the clip's picture depends on; null when it's the same as the original's.
    [ScriptIgnore] public string Look {
        get {
            if (Crop == null && Frame == null && Start < 0.05) return null;
            string what = Math.Round(Start * 10) + (Crop == null ? "" : "|" + Crop.X + "," + Crop.Y + "," + Crop.Width + "," + Crop.Height) + (Frame == null ? "" : "|" + Frame);
            using (var sha = SHA1.Create()) return BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(what))).Replace("-", "").Substring(0, 8);
        }
    }
    public bool HasSound { get { return Volume.Count > 0 || Muted.Count > 0; } }
    // Null when nothing differs from the original, so untouched clips leave no trace.
    public static ClipEdits Of(double start, double end, double duration, Crop crop, PictureFrame frame, IEnumerable<Track> tracks) {
        var e = new ClipEdits { Start = Math.Round(start, 3), End = Math.Round(end, 3), Crop = crop, Frame = frame == null ? null : frame.Key };
        foreach (var t in tracks) {
            if (Math.Abs(t.Volume - 1) > 0.001) e.Volume[t.Title] = Math.Round(t.Volume, 3);
            if (t.Muted) e.Muted.Add(t.Title);
        }
        bool whole = start < 0.01 && end > duration - 0.01;
        return whole && crop == null && frame == null && e.Volume.Count == 0 && e.Muted.Count == 0 ? null : e;
    }
    // The trim, crop and shape as an export of this clip, kept inside it in case the file has changed since.
    public Edit ToEdit(MediaInfo info) {
        double start = Math.Max(0, Math.Min(info.Duration - 0.5, Start)), end = Math.Min(info.Duration, Math.Max(start + 0.5, End));
        return new Edit { Start = start, End = end, Exact = start - Media.FastStart(info, start) > 0.008, Frame = PictureFrame.Of(Frame),
            Crop = Crop == null ? null : Crop.Fit(Crop.X, Crop.Y, Crop.Width, Crop.Height, info.Width, info.Height) };
    }
    // Sets a freshly read clip's tracks to the remembered sound.
    public void ApplySound(IEnumerable<Track> tracks) {
        foreach (var t in tracks) { double v; t.Volume = Volume.TryGetValue(t.Title, out v) ? v : 1; t.Muted = Muted.Contains(t.Title); }
    }
}

// Every clip's edits, in edits.json beside the settings, by the clip's path (like favorites).
public static class EditStore {
    static readonly string FilePath = Path.Combine(Data.Folder, "edits.json");
    static readonly object gate = new object();
    static Dictionary<string, ClipEdits> all;
    static Dictionary<string, ClipEdits> Loaded() {
        if (all != null) return all;
        var read = new Dictionary<string, ClipEdits>(StringComparer.OrdinalIgnoreCase);
        string text = null;
        // Briefly busy (another Clipper reading it, antivirus): try again. Never treat that as empty, or the next save would wipe everything.
        for (int attempt = 0; File.Exists(FilePath); attempt++) {
            try {
                using (var f = new FileStream(FilePath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var r = new StreamReader(f, Encoding.UTF8)) text = r.ReadToEnd();
                break;
            } catch (IOException) { if (attempt >= 10) throw; System.Threading.Thread.Sleep(100); }
        }
        if (text != null) {
            try {
                foreach (var kv in Json().Deserialize<Dictionary<string, ClipEdits>>(text))
                    if (kv.Value != null && kv.Value.End > kv.Value.Start) read[kv.Key] = kv.Value;
            } catch (Exception) {
                // A damaged file: keep it for a look later rather than lose it.
                try { File.Copy(FilePath, FilePath + ".bad", true); } catch { }
            }
        }
        return all = read;
    }
    static JavaScriptSerializer Json() { return new JavaScriptSerializer { MaxJsonLength = int.MaxValue }; }
    public static ClipEdits Get(string path) { lock (gate) { try { ClipEdits e; return Loaded().TryGetValue(path, out e) ? e : null; } catch (IOException) { return null; } } }
    public static void Set(string path, ClipEdits edits) {
        lock (gate) {
            if (edits == null) { if (!Loaded().Remove(path)) return; } else Loaded()[path] = edits;
            Save();
        }
    }
    public static void Move(string from, string to) {
        lock (gate) { ClipEdits e; if (!Loaded().TryGetValue(from, out e)) return; all.Remove(from); all[to] = e; try { Save(); } catch { all.Remove(to); all[from] = e; throw; } }
    }
    static void Save() {
        string temp = FilePath + ".new";
        File.WriteAllText(temp, Json().Serialize(all), new UTF8Encoding(false));
        if (File.Exists(FilePath)) File.Replace(temp, FilePath, null); else File.Move(temp, FilePath);
    }
}
