// New versions come from the project's GitHub releases. The tray app asks about once a day; nothing is installed
// until the user clicks Update, and never while a game is being recorded (the tray app decides that).
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Net;
using System.Text;
using System.Web.Script.Serialization;

public static class Updates {
    public const string SetupName = "Clipper-Setup.exe";       // the file each release must carry, with SetupName + ".sig" beside it
    // The public half of the owner's update key (signing-key.ps1). Only a setup signed with its private half is run.
    const string UpdateKey = "<RSAKeyValue><Modulus>0YqUU0xU9+PPOWduJrbxszf0UWA73Z7DDCY9C/63rXqwr7fC/gs7xdN/T8CzLMlQUyrf1QaoTzXQDuR81bi41Fuq0oa3F29XSUg3gzlylce00+F5NFr2boOcHlsuEcBBBxtaB1kqbfBqcqFVcfGLr8OMZp8/Iyylo12Mtvy4i2iAH0QKxQj9y6ffoj78WDyidBF+9mhJAf4Ch8k5LOQF2U1ax4A98E+sY/mTtwHUtbIuW4WUkv3S4u5ET1HBHJBX+ofeHV22P/qvZ5d8VrRSvXNMwE2E3pr6faDYvm6L4LgQcZlcNiSSU//VkDINXMjlfwYJKfRdkvmBhhQskPQgzj7p4iw1tOc6lA2bVvRbRxV3rU0xK1OYpK8FnM+Y40IPdHoIe0OnBJSxpbtFoVOybee5uM0Fs1FmY2wleNbJq+iYVaaIGVu5zI2/Q+xAhpQMQISWI7XlKWxorzb7D6WqdR1hyYfFGlup7dNb2gIWBvXFbGpdhtei2lQ17M5mU9up</Modulus><Exponent>AQAB</Exponent></RSAKeyValue>";
    public static string Current { get { try { return File.ReadAllText(Path.Combine(Media.Folder, "version.txt")).Trim(); } catch { return "0"; } } }

    // "1.10.0" is newer than "1.9.2": compared number by number, not as text.
    public static bool Newer(string candidate, string than) {
        Func<string, int[]> parts = v => v.TrimStart('v', 'V').Split('.').Select(p => { int n; return int.TryParse(p, out n) ? n : 0; }).ToArray();
        int[] a = parts(candidate), b = parts(than);
        for (int i = 0; i < Math.Max(a.Length, b.Length); i++) {
            int x = i < a.Length ? a[i] : 0, y = i < b.Length ? b[i] : 0;
            if (x != y) return x > y;
        }
        return false;
    }

    static Uri Test() {                                          // tests use a stand-in on this PC, and only there
        Uri u;
        return Uri.TryCreate(Environment.GetEnvironmentVariable("CLIPPER_TEST_UPDATES"), UriKind.Absolute, out u) && u.IsLoopback ? u : null;
    }
    // Only GitHub (or the local stand-in) may hand over a program to run.
    static bool Trusted(Uri u) {
        if (Test() != null) return u.IsLoopback;
        return u.Scheme == "https" && (u.Host == "github.com" || u.Host == "api.github.com" || u.Host.EndsWith(".githubusercontent.com"));
    }
    static HttpWebRequest Ask(string url) {
        var r = (HttpWebRequest)WebRequest.Create(url);
        r.UserAgent = "Clipper-updater";                         // GitHub refuses requests without one
        r.Accept = "application/vnd.github+json";
        r.Timeout = 20000;
        return r;
    }

    // The newest release if it is newer than this copy: its version and where its setup is. Null otherwise.
    public static string[] Latest() {
        var test = Test();
        string url = (test != null ? test.ToString().TrimEnd('/') : "https://api.github.com") + "/repos/Lemon-and-Vanilla/Clipper/releases/latest";
        string json;
        try { using (var a = Ask(url).GetResponse()) using (var s = new StreamReader(a.GetResponseStream())) json = s.ReadToEnd(); }
        catch (WebException e) { var a = e.Response as HttpWebResponse; if (a != null && a.StatusCode == HttpStatusCode.NotFound) return null; throw; }   // no release yet
        var release = (IDictionary<string, object>)new JavaScriptSerializer().DeserializeObject(json);
        string version = ((release["tag_name"] as string) ?? "").TrimStart('v', 'V');
        if (!System.Text.RegularExpressions.Regex.IsMatch(version, @"^\d+(\.\d+){0,3}$") || !Newer(version, Current)) return null;
        string[] found = null; string signature = null;
        foreach (IDictionary<string, object> asset in (IEnumerable)release["assets"]) {
            if (asset["name"] as string == SetupName + ".sig") signature = (string)asset["browser_download_url"];
            if (asset["name"] as string != SetupName) continue;
            object digest; asset.TryGetValue("digest", out digest);    // GitHub's "sha256:…" of the file, when it gives one
            found = new[] { version, (string)asset["browser_download_url"], digest as string ?? "", null };
        }
        if (found != null) found[3] = signature;
        return found;
    }

    // For the tray app: one line, "update <version>", "none" or "check-failed <why>".
    public static int CheckFromTray() {
        try { var found = Latest(); Say(found == null ? "none" : "update\t" + found[0]); return 0; }
        catch (Exception e) { Say("check-failed\t" + Line(e.Message)); return 1; }
    }

    // For the tray app: downloads the setup to the temp folder. "downloaded <path>" or "download-failed <why>".
    public static int DownloadFromTray() {
        try {
            var found = Latest();
            if (found == null) throw new Exception("There is no newer version.");
            var from = new Uri(found[1]);
            if (!Trusted(from)) throw new Exception("The download isn't on GitHub.");
            if (found[3] == null || !Trusted(new Uri(found[3]))) throw new Exception("This version isn't signed, so it won't be installed.");
            byte[] signature;
            try { using (var a = Ask(found[3]).GetResponse()) { if (!Trusted(a.ResponseUri)) throw new Exception(); using (var r0 = new StreamReader(a.GetResponseStream())) signature = Convert.FromBase64String(r0.ReadToEnd().Trim()); } }
            catch (Exception) { throw new Exception("This version's signature couldn't be read, so it won't be installed."); }
            foreach (var old in Directory.GetFiles(Path.GetTempPath(), "Clipper-Setup-*.exe*")) try { File.Delete(old); } catch { }     // earlier updates
            string to = Path.Combine(Path.GetTempPath(), "Clipper-Setup-" + found[0] + ".exe");
            var r = Ask(from.ToString());
            r.Accept = "application/octet-stream";
            r.Timeout = 10 * 60000;
            using (var a = r.GetResponse()) {
                if (!Trusted(a.ResponseUri)) throw new Exception("The download was sent somewhere other than GitHub.");
                using (var s = a.GetResponseStream()) using (var f = File.Create(to + ".partial")) s.CopyTo(f);
                if (a.ContentLength > 0 && new FileInfo(to + ".partial").Length != a.ContentLength) throw new Exception("The download was cut short. Try again later.");
            }
            if (found[2].StartsWith("sha256:")) {
                string sum;
                using (var f = File.OpenRead(to + ".partial")) using (var h = System.Security.Cryptography.SHA256.Create())
                    sum = string.Concat(h.ComputeHash(f).Select(b => b.ToString("x2")));
                if (sum != found[2].Substring(7).ToLowerInvariant()) { File.Delete(to + ".partial"); throw new Exception("The download doesn't match the release. Try again later."); }
            }
            if (!SignedByOwner(File.ReadAllBytes(to + ".partial"), found[0], signature)) { File.Delete(to + ".partial"); throw new Exception("This version isn't signed with Clipper's update key, so it won't be installed."); }
            if (File.Exists(to)) File.Delete(to);
            File.Move(to + ".partial", to);
            Say("downloaded\t" + to);
            return 0;
        } catch (Exception e) { Say("download-failed\t" + Line(e.Message)); return 1; }
    }

    // What is signed is the version and then the file, so an old signed setup can't be uploaded under a newer tag.
    public static byte[] Signed(string version, byte[] file) {
        var head = System.Text.Encoding.UTF8.GetBytes("Clipper-Setup " + version + "\n");
        var all = new byte[head.Length + file.Length];
        head.CopyTo(all, 0); file.CopyTo(all, head.Length);
        return all;
    }

    public static bool SignedByOwner(byte[] file, string version, byte[] signature) {
        string key = UpdateKey;
        if (Test() != null && Environment.GetEnvironmentVariable("CLIPPER_TEST_UPDATE_KEY") != null) key = File.ReadAllText(Environment.GetEnvironmentVariable("CLIPPER_TEST_UPDATE_KEY"));   // tests sign with their own key
        try {
            using (var rsa = new System.Security.Cryptography.RSACng()) {
                rsa.FromXmlString(key);
                return rsa.VerifyData(Signed(version, file), signature, System.Security.Cryptography.HashAlgorithmName.SHA256, System.Security.Cryptography.RSASignaturePadding.Pss);
            }
        } catch (Exception) { return false; }
    }

    static string Line(string s) { return s.Replace("\r", " ").Replace("\n", " ").Replace("\t", " "); }
    static void Say(string line) {
        // A program without a console can't choose its console's encoding, so write to the pipe directly.
        new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false)) { AutoFlush = true }.WriteLine(line);
    }
}
