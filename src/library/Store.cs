// Settings (the same settings.ini the recorder uses), and the list of clips on disk.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;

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
    public void Load() {
        values.Clear();
        if (!File.Exists(FilePath)) return;
        foreach (var line in File.ReadAllLines(FilePath, Encoding.UTF8)) {
            int eq = line.IndexOf('=');
            if (eq > 0 && line[0] != '#') values[line.Substring(0, eq)] = line.Substring(eq + 1);
        }
    }
    public string Get(string key, string otherwise) { string v; return values.TryGetValue(key, out v) ? v : otherwise; }
    public double Get(string key, double otherwise) { double v; return double.TryParse(Get(key, ""), NumberStyles.Float, CultureInfo.InvariantCulture, out v) ? v : otherwise; }
    public bool Get(string key, bool otherwise) { return Get(key, otherwise ? "1" : "0") == "1"; }
    public List<string> List(string key) { return Get(key, "").Split(new[] { '|' }, StringSplitOptions.RemoveEmptyEntries).ToList(); }
    public void Set(string key, string value) {
        Load();
        values[key] = value.Replace("\r", "").Replace("\n", "");
        var text = new StringBuilder("# Clip recorder settings. Lists are separated by |\n");
        foreach (var v in values) text.Append(v.Key).Append('=').Append(v.Value).Append('\n');
        File.WriteAllText(FilePath + ".new", text.ToString(), new UTF8Encoding(false));
        if (File.Exists(FilePath)) File.Replace(FilePath + ".new", FilePath, null); else File.Move(FilePath + ".new", FilePath);
    }
    public void Set(string key, double value) { Set(key, value.ToString("0.###", CultureInfo.InvariantCulture)); }
    public void Set(string key, bool value) { Set(key, value ? "1" : "0"); }
    public string ClipsFolder {
        get {
            var f = Get("clips_folder", "");
            if (f != "") return f;
            return new DriveInfo("D").DriveType == DriveType.Fixed ? @"D:\Clips" : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "Clips");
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
    // Our names repeat the game and date. Show just the date for those, and the name itself once it has been changed.
    public bool Named { get { return !System.Text.RegularExpressions.Regex.IsMatch(Name, @"\d{4}-\d\d-\d\d \d\d-\d\d-\d\d( \(\d+\))?$"); } }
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
    static Dictionary<string, string> thumbs;                 // key -> file. The clip's length is part of the file name.

    public static List<Clip> Scan(string folder) {
        Directory.CreateDirectory(ThumbFolder);
        lock (favorites) if (favorites.Count == 0 && File.Exists(FavoritesFile)) foreach (var l in File.ReadAllLines(FavoritesFile)) if (l != "") favorites.Add(l);
        thumbs = new Dictionary<string, string>();
        foreach (var t in Directory.EnumerateFiles(ThumbFolder, "*.jpg")) { var n = Path.GetFileNameWithoutExtension(t); int dash = n.IndexOf('-'); if (dash > 0) thumbs[n.Substring(0, dash)] = t; }
        var clips = new List<Clip>();
        if (!Directory.Exists(folder)) return clips;
        var root = new DirectoryInfo(folder);
        foreach (var dir in new[] { root }.Concat(root.EnumerateDirectories())) {
            IEnumerable<FileInfo> files;
            try { files = dir.EnumerateFiles("*.mp4").ToList(); } catch (Exception) { continue; }     // no permission: skip it
            foreach (var f in files) {
                var c = new Clip { Path = f.FullName, Name = Path.GetFileNameWithoutExtension(f.Name), Game = dir == root ? "Other" : dir.Name, Time = TimeOf(f), Bytes = f.Length };
                lock (favorites) c.Favorite = favorites.Contains(c.Path);
                string t;
                if (thumbs.TryGetValue(Key(c), out t)) UseThumb(c, t);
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
    static void UseThumb(Clip c, string file) {
        var n = Path.GetFileNameWithoutExtension(file);
        int ms;
        if (int.TryParse(n.Substring(n.IndexOf('-') + 1), out ms)) c.Seconds = ms / 1000.0;
        c.Thumb = file;
    }
    public static void MakeThumb(Clip c) {
        if (c.Thumb != null) return;
        string temp = Path.Combine(ThumbFolder, Guid.NewGuid().ToString("N") + ".tmp.jpg");
        double seconds = Media.Thumbnail(c.Path, temp);
        string final = Path.Combine(ThumbFolder, Key(c) + "-" + (int)(seconds * 1000) + ".jpg");
        if (File.Exists(final)) File.Delete(temp); else File.Move(temp, final);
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
        File.Move(c.Path, to);
        c.Path = to;
        c.Name = name;
        if (star) SetFavorite(c, true);
    }
}
