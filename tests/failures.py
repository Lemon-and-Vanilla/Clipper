"""Breaks things on purpose while the real tray app is running, and checks it recovers and says so."""
import os, re, subprocess, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from desk import *
from live import probe, GAME, APP, FF, window_of
LOG = os.path.join(APP, "agent.log"); SHOTS = r"C:\Dev\build\shots"; CLIPS = r"C:\Dev\build\test-clips"
results = []
def settings(**more):
    base = dict(clip_seconds=10, clips_folder=CLIPS, hotkey="Alt+F8", always_games="fake_game.exe"); base.update(more)
    with open(os.path.join(APP, "settings.ini"), "w", encoding="utf-8") as f: f.writelines(f"{k}={v}\n" for k, v in base.items())
def log(): return open(LOG, encoding="utf-8", errors="replace").read()
def wait(pattern, since, timeout):
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, log()[since:])
        if m: return m
        time.sleep(0.1)
def ok(name, good, note=""): results.append(good); print(("ok      " if good else "PROBLEM ") + name, note, flush=True)
def game(*args, mode="borderless"): return subprocess.Popen([GAME, "--mode", mode, "--load", "100", "--cap", "120", "--seconds", "1000", *args], stdout=subprocess.DEVNULL)
def recorder_pid():                                  # the newest: a closed game's recorder may still be holding its last minute next to it
    out = subprocess.run(["powershell.exe", "-NoProfile", "-Command", f"(Get-Process recorder -ErrorAction SilentlyContinue | Where-Object Path -eq '{APP}\\recorder.exe' | Sort-Object StartTime | Select-Object -Last 1).Id"], capture_output=True, text=True).stdout.split()
    return int(out[-1]) if out else 0
def save(timeout=15):
    n = len(log()); hotkey()
    m = wait(r"recorder: saved\t(.+?)\t([\d.]+)(\telsewhere)?", n, timeout)
    return (m.group(1), float(m.group(2)), bool(m.group(3))) if m else None
def brightness(path, at):
    raw = subprocess.run([os.path.join(FF, "ffmpeg.exe"), "-v", "error", "-ss", str(at), "-i", path, "-frames:v", "1", "-vf", "scale=32:18,format=gray", "-f", "rawvideo", "-"], capture_output=True).stdout
    return sum(raw) / max(1, len(raw))
def fresh(*args, **kw):
    n = len(log()); g = game(*args, **kw); assert wait(r"recorder: ready", n, 15), "never started"; return g, n
def end(g):
    n = len(log()); g.kill(); g.wait(); wait("target-closed", n, 10); time.sleep(0.3)

settings()
# A test copy of the tray app (its own window name), so the owner's running tray app is never started a second time or shown a menu.
os.environ["CLIPPER_TEST_NAME"] = "Failures"
env = dict(os.environ)
agent = subprocess.Popen([os.path.join(APP, "agent.exe")], env=env); time.sleep(2)
try:
    only = sys.argv[1:]
    want = lambda k: not only or k in only
    if want("kill"):
        g, n = fresh(); time.sleep(12)
        n = len(log()); subprocess.run(["taskkill", "/F", "/PID", str(recorder_pid())], capture_output=True)
        t = time.time(); m = wait(r"recorder: ready", n, 10)
        ok("recorder crash restarts", bool(m), "back in %.1f s" % (time.time() - t)); ok("and says so", bool(wait("Recording restarted", n, 1)))
        time.sleep(4); s = save(); ok("saves again after a crash", bool(s), str(s)); end(g)
    if want("freeze"):
        g, n = fresh(); time.sleep(3); n = len(log())
        h = ctypes.windll.kernel32.OpenProcess(0x0800, False, recorder_pid()); ctypes.windll.ntdll.NtSuspendProcess(ctypes.c_void_p(h))
        t = time.time(); ok("frozen recorder is replaced", bool(wait(r"recorder: ready", n, 45)), "after %.0f s" % (time.time() - t)); end(g)
    if want("spam"):
        g, n = fresh(); time.sleep(8); n = len(log())
        for _ in range(8): hotkey(); time.sleep(0.15)
        time.sleep(6); paths = re.findall(r"recorder: saved\t(.+?)\t", log()[n:]); c = len(set(paths)); ok("8 quick presses make 8 different clips", c == 8 and all(os.path.exists(p) for p in paths), str(c)); end(g)
    if want("resize"):
        g, n = fresh("--resize-at", "8", mode="window"); time.sleep(22); s = save()
        info, times, gaps, err = probe(s[0]); v = info["streams"][0]
        ok("window resized while recording", (v["width"], v["height"]) != (1600, 900) and not err and max(gaps) < 0.018, "%sx%s, %.1f s" % (v["width"], v["height"], s[1])); end(g)
    if want("hang"):
        g, n = fresh("--hang-at", "6"); time.sleep(14); s = save()
        info, times, gaps, err = probe(s[0]); ok("game hung for 10 s", not err and max(gaps) < 0.018, "%.1f s, %d frames" % (s[1], len(times))); end(g)
    if want("minimize"):
        g, n = fresh(); w = window_of(g.pid); time.sleep(6); u.ShowWindow(w, 6); time.sleep(5); s = save()
        info, times, gaps, err = probe(s[0]); ok("minimized", not err and max(gaps) < 0.018, "%.1f s" % s[1])
        u.ShowWindow(w, 9); u.SetForegroundWindow(w); time.sleep(12); s = save(); ok("and back", brightness(s[0], 5) > 30, "light %.0f" % brightness(s[0], 5)); end(g)
    if want("blocked"):
        g, n = fresh("--blocked", "1"); m = wait(r"recorder: fallback", n, 20); ok("blocked window falls back to the monitor", bool(m))
        time.sleep(13); s = save(); light = [brightness(s[0], t) for t in (2, 5, 8)]
        ok("monitor picture is in the clip", min(light) > 100, str([round(x) for x in light]))
        s = save(); shot(SHOTS + r"\popup_hidden.png", 1960, 0, 600, 200)
        subprocess.run([os.path.join(FF, "ffmpeg.exe"), "-y", "-v", "error", "-sseof", "-0.1", "-i", s[0], "-frames:v", "1", "-vf", "crop=600:200:1960:0", SHOTS + r"\popup_clip.png"]); end(g)
    if want("folder"):
        videos = os.path.join(os.environ["USERPROFILE"], "Videos", "Clips"); existed = os.path.exists(videos)
        settings(clips_folder=r"Q:\Nowhere"); time.sleep(3); g, n = fresh(); time.sleep(5); s = save()
        ok("missing drive: clip goes to Videos", bool(s) and s[2] and os.path.exists(s[0]), str(s and s[0]))
        if s: os.remove(s[0]); os.rmdir(os.path.dirname(s[0]))
        if not existed and os.path.isdir(videos) and not os.listdir(videos): os.rmdir(videos)
        end(g); settings(); time.sleep(3)
    if want("settings"):
        g, n = fresh(); time.sleep(5); n = len(log()); settings(clip_seconds=15); time.sleep(6)
        ok("new clip length applies without a restart", "starting recorder" not in log()[n:] and "recorder ended" not in log()[n:])
        time.sleep(18); s = save(); ok("and is used", bool(s) and 15 <= s[1] < 16.2, str(s and s[1])); end(g); settings()
    if want("second"):
        g, n = fresh(); time.sleep(3); n = len(log()); g2 = game(mode="window"); time.sleep(14)
        ok("second game takes over", "starting recorder" in log()[n:]); end(g2); g.kill()
finally:
    subprocess.run([os.path.join(APP, "agent.exe"), "--quit"], env=env, timeout=40)
    print("ALL OK" if all(results) else "PROBLEMS", len(results), "checks; agent exit", agent.wait(10))
