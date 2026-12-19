// Plays clips by running mpv.exe inside our window and talking to it through its control pipe.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Pipes;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows;
using System.Windows.Interop;

public class VideoHost : HwndHost {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateWindowExW(int ex, string cls, string name, int style, int x, int y, int w, int h, IntPtr parent, IntPtr menu, IntPtr inst, IntPtr p);
    [DllImport("user32.dll")] static extern bool DestroyWindow(IntPtr h);
    protected override HandleRef BuildWindowCore(HandleRef parent) {
        // WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, painted in surface-1 below until mpv draws
        return new HandleRef(this, CreateWindowExW(0, "static", "", 0x40000000 | 0x10000000 | 0x02000000, 0, 0, 10, 10, parent.Handle, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero));
    }
    protected override void DestroyWindowCore(HandleRef h) { DestroyWindow(h.Handle); }
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, int[] r);
    [DllImport("user32.dll")] static extern int FillRect(IntPtr dc, int[] r, IntPtr brush);
    [DllImport("user32.dll")] static extern bool ValidateRect(IntPtr h, IntPtr r);
    [DllImport("gdi32.dll")] static extern IntPtr CreateSolidBrush(int color);
    static readonly IntPtr brush = CreateSolidBrush(0x1B1813);     // Lumen's surface-1, written blue-green-red
    protected override IntPtr WndProc(IntPtr h, int message, IntPtr w, IntPtr l, ref bool handled) {
        if (message == 0x14) { var r = new int[4]; GetClientRect(h, r); FillRect(w, r, brush); handled = true; return new IntPtr(1); }      // WM_ERASEBKGND
        if (message == 0x0F) { ValidateRect(h, IntPtr.Zero); handled = true; return IntPtr.Zero; }                                        // WM_PAINT
        return base.WndProc(h, message, w, l, ref handled);
    }
}

public class Mpv : IDisposable {
    readonly Process process;
    readonly NamedPipeClientStream pipe;
    readonly BlockingCollection<string> outbox = new BlockingCollection<string>();
    readonly JavaScriptSerializer json = new JavaScriptSerializer();
    public event Action<string, object> Changed;                 // property name and value, on a background thread
    static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    public Mpv(IntPtr window) {
        string name = "clipper-" + Process.GetCurrentProcess().Id + "-" + Guid.NewGuid().ToString("N").Substring(0, 8);
        process = Process.Start(new ProcessStartInfo(Path.Combine(Media.Folder, "mpv.exe"),
            "--no-config --idle=yes --force-window=yes --keep-open=yes --osc=no --osd-level=0 --input-default-bindings=no --input-vo-keyboard=no --cursor-autohide=no " +
            "--hwdec=auto-safe --load-scripts=no --ytdl=no --sub-auto=no --audio-file-auto=no --hr-seek=yes --background-color=#13181B --terminal=no --loop-file=inf " +
            "--wid=" + window.ToInt64() + " --input-ipc-server=\\\\.\\pipe\\" + name) { UseShellExecute = false, CreateNoWindow = true });
        Jobs.EndWithUs(process);
        process.EnableRaisingEvents = true;
        process.Exited += (s, e) => { var changed = Changed; if (changed != null) changed("exited", null); };       // crashed, or closed with the editor
        pipe = new NamedPipeClientStream(".", name, PipeDirection.InOut, PipeOptions.Asynchronous);
        new Thread(Write) { IsBackground = true }.Start();
    }
    void Write() {
        try {
            pipe.Connect(10000);
            new Thread(Read) { IsBackground = true }.Start();
            foreach (var line in outbox.GetConsumingEnumerable()) { var b = Encoding.UTF8.GetBytes(line + "\n"); pipe.Write(b, 0, b.Length); pipe.Flush(); }
        } catch (Exception) { }                                  // mpv was closed
    }
    void Read() {
        try {
            var reader = new StreamReader(pipe, Encoding.UTF8);
            for (string line; (line = reader.ReadLine()) != null;) {
                var o = json.DeserializeObject(line) as Dictionary<string, object>;
                object e, n, d;
                if (o == null || !o.TryGetValue("event", out e)) continue;
                if ((string)e == "property-change") { o.TryGetValue("name", out n); o.TryGetValue("data", out d); if (Changed != null) Changed((string)n, d); }
                else if (Changed != null) Changed((string)e, null);
            }
        } catch (Exception) { }
    }
    public void Command(params object[] args) { if (!outbox.IsAddingCompleted) outbox.Add(json.Serialize(new { command = args })); }
    public void Set(string property, object value) { Command("set_property", property, value); }
    public void Observe(string property) { Command("observe_property", 1, property); }
    public void Seek(double seconds, bool exact) { Command("seek", seconds, exact ? "absolute+exact" : "absolute+keyframes"); }

    public void Load(string path, string mix, double start = 0) {
        Set("lavfi-complex", "");
        Command("loadfile", path, "replace", -1, new Dictionary<string, string> { { "lavfi-complex", mix ?? "" }, { "aid", mix == null ? "no" : "auto" }, { "pause", "no" }, { "start", start.ToString("0.###", Inv) } });
    }
    // mpv numbers sound tracks from 1.
    public static string Mix(MediaInfo info) { return Media.MixFilter(info.Parts, t => "[aid" + (t.Index + 1) + "]", "ao"); }

    public void Dispose() {
        outbox.CompleteAdding();
        try { process.Kill(); process.WaitForExit(2000); } catch { }      // it keeps the clip open until it has really gone
        pipe.Dispose();
    }
}

// Makes Windows end our helper programs with us, even if we crash.
public static class Jobs {
    [StructLayout(LayoutKind.Sequential)] struct Basic { public long a, b; public uint Flags; public UIntPtr c, d; public uint e; public UIntPtr f; public uint g, h; }
    [StructLayout(LayoutKind.Sequential)] struct Extended { public Basic Basic; public ulong a, b, c, d, e, f; public UIntPtr g, h, i, j; }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr CreateJobObjectW(IntPtr a, string n);
    [DllImport("kernel32.dll")] static extern bool SetInformationJobObject(IntPtr job, int kind, ref Extended info, int size);
    [DllImport("kernel32.dll")] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    static readonly IntPtr job = Make();
    static IntPtr Make() {
        var j = CreateJobObjectW(IntPtr.Zero, null);
        var e = new Extended(); e.Basic.Flags = 0x2000;           // kill on close
        SetInformationJobObject(j, 9, ref e, Marshal.SizeOf(typeof(Extended)));
        return j;
    }
    public static void EndWithUs(Process p) { try { AssignProcessToJobObject(job, p.Handle); } catch { } }
}
