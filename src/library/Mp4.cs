// Reads where the keyframes are from an MP4's own index. Asking ffprobe means reading the whole file, which takes
// minutes for an hour-long recording on a hard drive.
using System;
using System.Collections.Generic;
using System.IO;

public static class Mp4 {
    // Null when the file has no such index (a recording cut off by a crash, or another kind of file): ask ffprobe then.
    public static List<double> Keyframes(string path) {
        try {
            using (var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete)) {
                var head = new byte[16];
                for (long at = 0; at + 8 <= f.Length;) {
                    f.Position = at;
                    int got = f.Read(head, 0, 16);
                    long size = U32(head, 0), skip = 8;
                    if (size == 1 && got == 16) { size = (long)U64(head, 8); skip = 16; } else if (size == 0) size = f.Length - at;
                    if (size < skip) return null;
                    if (Name(head, 4) == "moof") return null;
                    if (Name(head, 4) == "moov") {
                        if (size > 512 << 20 || at + size > f.Length) return null;
                        var moov = new byte[size - skip];
                        f.Position = at + skip;
                        for (int n = 0, r; n < moov.Length; n += r) if ((r = f.Read(moov, n, moov.Length - n)) == 0) return null;
                        return FromMoov(moov);
                    }
                    at += size;
                }
            }
        } catch (IOException) { } catch (IndexOutOfRangeException) { } catch (ArgumentException) { } catch (OverflowException) { }
        return null;
    }

    struct Box { public int At, End; public bool Found { get { return End > 0; } } }
    static uint U32(byte[] b, int i) { return (uint)(b[i] << 24 | b[i + 1] << 16 | b[i + 2] << 8 | b[i + 3]); }
    static ulong U64(byte[] b, int i) { return (ulong)U32(b, i) << 32 | U32(b, i + 4); }
    static string Name(byte[] b, int i) { return "" + (char)b[i] + (char)b[i + 1] + (char)b[i + 2] + (char)b[i + 3]; }
    static IEnumerable<KeyValuePair<string, Box>> Boxes(byte[] b, int at, int end) {
        while (at + 8 <= end) {
            long size = U32(b, at);
            if (size < 8 || at + size > end) yield break;
            yield return new KeyValuePair<string, Box>(Name(b, at + 4), new Box { At = at + 8, End = (int)(at + size) });
            at += (int)size;
        }
    }
    static Box Find(byte[] b, Box inside, params string[] names) {
        foreach (var name in names) {
            var next = new Box();
            foreach (var x in Boxes(b, inside.At, inside.End)) if (x.Key == name) { next = x.Value; break; }
            if (!next.Found) return next;
            inside = next;
        }
        return inside;
    }

    static List<double> FromMoov(byte[] b) {
        var whole = new Box { At = 0, End = b.Length };
        var mvhd = Find(b, whole, "mvhd");
        if (!mvhd.Found || Find(b, whole, "mvex").Found) return null;       // cut off by a crash: this index only covers the first second
        double movieScale = U32(b, mvhd.At + (b[mvhd.At] == 1 ? 20 : 12));
        foreach (var x in Boxes(b, 0, b.Length)) {
            if (x.Key != "trak") continue;
            var hdlr = Find(b, x.Value, "mdia", "hdlr");
            if (!hdlr.Found || Name(b, hdlr.At + 8) != "vide") continue;
            var mdhd = Find(b, x.Value, "mdia", "mdhd");
            var stbl = Find(b, x.Value, "mdia", "minf", "stbl");
            if (!mdhd.Found || !stbl.Found) return null;
            Box stts = Find(b, stbl, "stts"), stss = Find(b, stbl, "stss"), ctts = Find(b, stbl, "ctts"), elst = Find(b, x.Value, "edts", "elst");
            if (!stts.Found || !stss.Found) return null;
            double scale = U32(b, mdhd.At + (b[mdhd.At] == 1 ? 20 : 12)), shift = 0;
            if (elst.Found) {                              // where in the film this track begins
                bool wide = b[elst.At] == 1;
                double wait = 0;
                for (uint i = 0, n = U32(b, elst.At + 4); i < n; i++) {
                    int e = elst.At + 8 + (int)i * (wide ? 20 : 12);
                    double length = wide ? U64(b, e) : U32(b, e), from = wide ? (long)U64(b, e + 8) : (int)U32(b, e + 4);
                    if (from < 0) { wait += length / movieScale; continue; }
                    shift = wait - from / scale;
                    break;
                }
            }
            // Walk the frames once; the keyframe numbers are in order.
            var keys = new List<double>();
            uint keyCount = U32(b, stss.At + 4), k = 0, runs = U32(b, stts.At + 4), run = 0, inRun = 0, waits = ctts.Found ? U32(b, ctts.At + 4) : 0, w = 0, inWait = 0;
            double time = 0;
            for (uint frame = 1; k < keyCount && run < runs; frame++) {
                double late = w < waits ? (int)U32(b, ctts.At + 12 + (int)w * 8) : 0;
                if (U32(b, stss.At + 8 + (int)k * 4) == frame) { keys.Add((time + late) / scale + shift); k++; }
                time += U32(b, stts.At + 12 + (int)run * 8);
                if (++inRun >= U32(b, stts.At + 8 + (int)run * 8)) { run++; inRun = 0; }
                if (w < waits && ++inWait >= U32(b, ctts.At + 8 + (int)w * 8)) { w++; inWait = 0; }
            }
            keys.Sort();
            return keys.Count > 0 ? keys : null;
        }
        return null;
    }
}
