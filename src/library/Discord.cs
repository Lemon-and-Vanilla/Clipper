// Posts clips to a Discord channel through a webhook: a private link, made in the channel's settings, that lets an app
// post there without a bot. Nothing is ever sent unless the user asks for that clip.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;

public static class Discord {
    // Anyone with the link can post in the channel, so it is encrypted for this Windows account and kept out of settings.ini.
    static readonly string KeyFile = Path.Combine(Data.Folder, "discord.key");
    static readonly Regex Shape = new Regex(@"^https://(?:(?:ptb|canary)\.)?discord(?:app)?\.com/api/(?:v\d+/)?webhooks/(\d+/[\w-]+)/?$");

    public static bool IsLink(string text) { return text != null && Shape.IsMatch(text.Trim()); }
    public static string Link {
        get { try { return Encoding.UTF8.GetString(ProtectedData.Unprotect(File.ReadAllBytes(KeyFile), null, DataProtectionScope.CurrentUser)); } catch { return null; } }
        set {
            if (value == null) { try { File.Delete(KeyFile); } catch { } return; }
            File.WriteAllBytes(KeyFile, ProtectedData.Protect(Encoding.UTF8.GetBytes(value.Trim()), null, DataProtectionScope.CurrentUser));
        }
    }

    static HttpWebRequest Ask(string link, string method, string query) {
        var m = Shape.Match(link ?? "");
        if (!m.Success) throw new Exception("No Discord channel is set up. Add one in Settings.");
        string server = "https://discord.com/api/v10";
        Uri test;                                                  // tests use a stand-in on this PC, and only there
        if (Uri.TryCreate(Environment.GetEnvironmentVariable("CLIPPER_TEST_DISCORD"), UriKind.Absolute, out test) && test.IsLoopback) server = test.ToString().TrimEnd('/');
        var r = (HttpWebRequest)WebRequest.Create(server + "/webhooks/" + m.Groups[1].Value + query);
        r.Method = method;
        r.UserAgent = "DiscordBot (clipper, 1)";
        r.AllowAutoRedirect = false;                               // never hand the link to another address
        r.Timeout = 60000;
        return r;
    }
    static string Answer(HttpWebRequest r) {
        using (var a = r.GetResponse()) using (var s = new StreamReader(a.GetResponseStream())) return s.ReadToEnd();
    }

    // The webhook's name. Doesn't post anything.
    public static string Check(string link) {
        try {
            object name;
            ((Dictionary<string, object>)new JavaScriptSerializer().DeserializeObject(Answer(Ask(link.Trim(), "GET", "")))).TryGetValue("name", out name);
            return name as string ?? "Webhook";
        } catch (WebException e) { throw new Exception(Explain(e)); }
    }

    static string Explain(WebException e) {
        var a = e.Response as HttpWebResponse;
        if (a == null) return e.Status == WebExceptionStatus.RequestCanceled || e.Status == WebExceptionStatus.Timeout ? "The upload took too long. Check your internet connection." : "Couldn't reach Discord. Check your internet connection.";
        switch ((int)a.StatusCode) {
            case 401: case 403: case 404: return "The channel link no longer works. Paste a new one in Settings.";
            case 413: return "Discord says the clip is too big. Check the server's boost level in Settings.";
            case 429: return "Discord is busy. Try again in a minute.";
        }
        return "Discord answered with error " + (int)a.StatusCode + ". Try again later.";
    }

    // perSecond: the most bytes to send each second, so an upload during a game doesn't take the whole connection. 0 = no limit.
    public static void Post(string link, string text, string file, string fileName, int perSecond, Action<double> progress, CancellationToken cancel) {
        for (int attempt = 0; ; attempt++) {
            string mark = "----clipper" + Guid.NewGuid().ToString("N");
            var json = new JavaScriptSerializer().Serialize(new Dictionary<string, object> {
                { "content", text ?? "" }, { "allowed_mentions", new Dictionary<string, object> { { "parse", new string[0] } } } });      // a clip's name can't ping anyone
            var head = "--" + mark + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n" + json + "\r\n";
            if (file != null) head += "--" + mark + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"" + Regex.Replace(fileName, "[\"\r\n\\\\]", "_") + "\"\r\nContent-Type: video/mp4\r\n\r\n";
            byte[] start = Encoding.UTF8.GetBytes(head), end = Encoding.UTF8.GetBytes((file != null ? "\r\n" : "") + "--" + mark + "--\r\n");
            var r = Ask(link, "POST", "?wait=true");
            r.ContentType = "multipart/form-data; boundary=" + mark;
            r.AllowWriteStreamBuffering = false;
            r.ContentLength = start.Length + (file == null ? 0 : new FileInfo(file).Length) + end.Length;
            r.Timeout = 30 * 60000;                                // this covers the whole upload; a dead connection is caught by the next line
            r.ReadWriteTimeout = 60000;
            r.ServicePoint.Expect100Continue = false;
            try {
                using (cancel.Register(r.Abort)) {
                    using (var to = r.GetRequestStream()) {
                        to.Write(start, 0, start.Length);
                        if (file != null) using (var from = File.OpenRead(file)) {
                            var block = new byte[32768];
                            var clock = System.Diagnostics.Stopwatch.StartNew();
                            long sent = 0;
                            for (int n; (n = from.Read(block, 0, block.Length)) > 0;) {
                                to.Write(block, 0, n);
                                sent += n;
                                if (progress != null) progress((double)sent / from.Length);
                                if (perSecond > 0) { double early = sent * 1000.0 / perSecond - clock.ElapsedMilliseconds; if (early > 1) Thread.Sleep((int)early); }
                            }
                        }
                        to.Write(end, 0, end.Length);
                    }
                    Answer(r);
                }
                return;
            } catch (WebException e) {
                cancel.ThrowIfCancellationRequested();
                var a = e.Response as HttpWebResponse;
                double wait;
                if (a != null && (int)a.StatusCode == 429 && attempt == 0 && double.TryParse(a.Headers["Retry-After"], System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out wait) && wait <= 60) {
                    cancel.WaitHandle.WaitOne((int)(wait * 1000) + 250);
                    continue;
                }
                throw new Exception(Explain(e));
            } catch (Exception) { cancel.ThrowIfCancellationRequested(); throw; }
        }
    }

    // What "send this clip" does right after saving: the whole clip, with the sounds and size from Settings.
    // Prints one line for the tray app.
    public static int SendFromTray(string path) {
        // A program without a console can't choose its console's encoding, so write to the pipe directly.
        var say = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false)) { AutoFlush = true };
        try {
            using (var one = new Mutex(false, "ClipperSending")) {     // one at a time
                try { one.WaitOne(); } catch (AbandonedMutexException) { }
                try {
                    var settings = new Settings();
                    string link = Link;
                    if (link == null) throw new Exception("No Discord channel is set up. Add one in Settings.");
                    var info = Media.Read(path);
                    var saved = EditStore.Get(path);                  // a clip already edited is sent as edited
                    var edit = saved != null ? saved.ToEdit(info) : new Edit { End = info.Duration };
                    foreach (var t in info.Parts) {
                        t.Volume = settings.Get(t.Title == "Microphone" ? "volume_mic" : t.Title == "Voice chat" ? "volume_voice" : t.Title == "Everything else" ? "volume_other" : "volume_game", 1.0);
                        t.Muted = false;
                    }
                    if (saved != null && saved.HasSound) saved.ApplySound(info.Parts);     // only a clip whose sound was changed overrides Settings
                    foreach (var t in info.Parts)                    // what Settings says never to send stays out either way
                        if (t.Title == "Microphone" && !settings.Get("discord_send_mic", true) || t.Title == "Voice chat" && !settings.Get("discord_send_voice", true)) t.Muted = true;
                    string folder = SharedFolder(), name = Path.GetFileNameWithoutExtension(path), small = Path.Combine(folder, name + " (sent).mp4");
                    Media.Export(path, small, info, edit, true, settings.Get("discord_server_mb", 20.0), null, CancellationToken.None);
                    try { Post(link, "", small, name + ".mp4", 1000000, null, CancellationToken.None); }
                    finally { try { File.Delete(small); } catch { } }
                } finally { one.ReleaseMutex(); }
            }
            say.WriteLine("sent");
            return 0;
        } catch (Exception e) { say.WriteLine("send-failed\t" + e.Message.Replace("\r", " ").Replace("\n", " ").Replace("\t", " ")); return 1; }
    }

    // Files made for Discord are only needed briefly.
    public static string SharedFolder() {
        string folder = Path.Combine(Data.Folder, "shared");
        Directory.CreateDirectory(folder);
        foreach (var f in Directory.GetFiles(folder, "*.mp4*")) if (File.GetLastWriteTime(f) < DateTime.Now.AddDays(-2)) try { File.Delete(f); } catch { }
        return folder;
    }
}
