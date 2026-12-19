"""Runs the real recorder against the test game and checks the clips it makes. Needs a desktop, so it is not part of build.ps1.
Usage: python live.py [--mode second|borderless|exclusive|window] [--load N] [--cap N] [--run SECONDS] [--clip SECONDS] [--saves N]"""
import argparse, array, ctypes, json, os, subprocess, sys, threading, time
from ctypes import wintypes

APP = os.environ.get("CLIP_APP", r"C:\Dev\build\app")
if not APP.lower().startswith("c:\\dev\\build\\"): raise SystemExit("STOPPED: tests only run against a build folder under C:\\Dev\\build, never the installed copy")
GAME = r"C:\Dev\build\m0\bin\fake_game.exe"
FF = next(os.path.join(r"C:\Dev\build\tools\ffmpeg", d, "bin") for d in os.listdir(r"C:\Dev\build\tools\ffmpeg"))
u = ctypes.windll.user32

def window_of(pid, tries=100):
    for _ in range(tries):
        found = []
        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def each(h, _l):
            p = wintypes.DWORD()
            u.GetWindowThreadProcessId(h, ctypes.byref(p))
            if p.value == pid and u.IsWindowVisible(h): found.append(h)
            return True
        u.EnumWindows(each, 0)
        if found: return found[0]
        time.sleep(0.1)
    raise SystemExit("no game window")

class Recorder:
    def __init__(self, *args):
        self.p = subprocess.Popen([os.path.join(APP, "recorder.exe"), *map(str, args)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8", bufsize=1)
        self.lines, self.new = [], threading.Condition()
        threading.Thread(target=self.read, daemon=True).start()
    def read(self):
        for line in self.p.stdout:
            with self.new:
                self.lines.append((time.time(), line.rstrip("\n").split("\t")))
                self.new.notify_all()
        with self.new: self.new.notify_all()
    def send(self, text): self.p.stdin.write(text + "\n"); self.p.stdin.flush()
    def wait(self, kinds, timeout, start=0):
        end = time.time() + timeout
        with self.new:
            while True:
                for i in range(start, len(self.lines)):
                    if self.lines[i][1][0] in kinds: return i, self.lines[i][1]
                left = end - time.time()
                if left <= 0 or self.p.poll() is not None: return None, None
                self.new.wait(min(left, 0.5))
    def cpu(self):
        c, e, k, us = (wintypes.FILETIME() for _ in range(4))
        ctypes.windll.kernel32.GetProcessTimes(wintypes.HANDLE(int(self.p._handle)), *(ctypes.byref(x) for x in (c, e, k, us)))
        f = lambda t: (t.dwHighDateTime << 32 | t.dwLowDateTime) / 1e7
        return f(k) + f(us)
    def quit(self):
        self.send("quit")
        return self.p.wait(20)

def probe(path):
    out = subprocess.run([os.path.join(FF, "ffprobe.exe"), "-v", "error", "-show_streams", "-show_format", "-of", "json", path], capture_output=True, text=True, encoding="utf-8")
    info = json.loads(out.stdout)
    pts = subprocess.run([os.path.join(FF, "ffprobe.exe"), "-v", "error", "-select_streams", "v", "-show_entries", "packet=pts_time,flags", "-of", "csv=p=0", path], capture_output=True, text=True).stdout.split()
    times = sorted(float(x.split(",")[0]) for x in pts)
    gaps = [b - a for a, b in zip(times, times[1:])]
    decode = subprocess.run([os.path.join(FF, "ffmpeg.exe"), "-v", "warning", "-i", path, "-map", "0", "-f", "null", "-"], capture_output=True, text=True)
    return info, times, gaps, decode.stderr.strip()

def sync(path, track=1):
    """When each flash and each beep starts, in ms. Returns beep minus flash for every pair."""
    run = lambda *x: subprocess.run([os.path.join(FF, "ffmpeg.exe"), "-v", "error", "-i", path, *x, "-"], capture_output=True).stdout
    v = run("-map", "0:v", "-vf", "scale=32:18,format=gray", "-f", "rawvideo")
    light = [sum(v[i:i + 576]) / 576 > 225 for i in range(0, len(v), 576)]
    # Place decoded audio on the clip's own timeline, so a late stream start counts too.
    info = json.loads(subprocess.run([os.path.join(FF, "ffprobe.exe"), "-v", "error", "-show_streams", "-of", "json", path], capture_output=True, text=True).stdout)
    lead = float(info["streams"][1 + track]["start_time"]) * 1000
    a = array.array("h", run("-map", "0:a:%d" % track, "-ac", "1", "-f", "s16le"))
    loud = [max(abs(x) for x in a[i:i + 48]) > 150 for i in range(0, len(a), 48)]
    edge = lambda flags, quiet: [i for i in range(quiet, len(flags)) if flags[i] and not any(flags[i - quiet:i])]
    flashes = [i * 1000 / 60 for i in edge(light, 30)]
    beeps = [i + lead for i in edge(loud, 500)]
    return [round(b - f) for f in flashes for b in beeps if abs(b - f) < 400]

def check(path, want):
    info, times, gaps, errors = probe(path)
    print(os.path.basename(path), "%.1f MB" % (os.path.getsize(path) / 1048576), "wanted", want, "s")
    v = info["streams"][0]
    for s in info["streams"]:
        print("   ", s["codec_type"], s["codec_name"], s.get("width", ""), s.get("height", ""), "start", s["start_time"], "dur", s["duration"], s["tags"].get("handler_name", ""), "default" if s["disposition"]["default"] else "")
    ok = len(info["streams"]) == 6 and not errors and max(gaps) < 0.018 and want <= float(v["duration"]) < want + 1.2
    ok = ok and all(abs(float(s["start_time"])) < 0.05 and abs(float(s["duration"]) - float(v["duration"])) < 0.06 for s in info["streams"])
    if errors: print("    decode:", errors[:500])
    print("    largest video gap %.1f ms" % (max(gaps) * 1000), "OK" if ok else "PROBLEM")
    return ok

if __name__ == "__main__":
    a = argparse.ArgumentParser()
    a.add_argument("--mode", default="second"); a.add_argument("--load", default="100"); a.add_argument("--cap", default="0")
    a.add_argument("--run", type=float, default=20); a.add_argument("--clip", type=int, default=15); a.add_argument("--saves", type=int, default=2)
    a = a.parse_args()
    game = subprocess.Popen([GAME, "--mode", a.mode, "--load", a.load, "--cap", a.cap, "--seconds", "100000"], stdout=subprocess.DEVNULL)
    try:
        r = Recorder("--window", window_of(game.pid), "--process", game.pid, "--name", "Test: game?", "--folder", r"C:\Dev\build\test-clips", "--seconds", a.clip)
        print(r.wait(["ready", "error"], 15))
        t, c = time.time(), r.cpu()
        time.sleep(a.run)
        ok = True
        start = len(r.lines)
        for _ in range(a.saves): r.send("save"); time.sleep(0.3)
        for _ in range(a.saves):
            began = time.time()
            i, e = r.wait(["saved", "save-failed"], 30, start)
            if not e or e[0] != "saved": print("save problem", e); ok = False; break
            start = i + 1
            ok = check(e[1], a.clip) and ok
        print("recorder CPU: %.2f%% of one core" % (100 * (r.cpu() - c) / (time.time() - t)))
        r.send("status"); print(r.wait(["status"], 5)[1])
        game.kill(); game.wait()
        i, e = r.wait(["target-closed"], 10); print("after game closed:", e)
        start = len(r.lines); time.sleep(1); r.send("save 10")
        i, e = r.wait(["saved", "save-failed"], 10, start)
        ok = bool(e) and e[0] == "saved" and check(e[1], 10) and ok
        print("exit code", r.quit(), "ALL OK" if ok else "PROBLEMS")
    finally: game.kill()
