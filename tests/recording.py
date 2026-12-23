"""Long recordings, with the real recorder and with a test copy of the tray app (never the owner's).
Usage: python recording.py recorder|quiet|tray      (about a minute each)
"recorder" and "quiet" stay off the main screen and never take focus. "tray" opens full-screen test games: ask first."""
import glob, os, re, shutil, subprocess, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from live import APP, GAME, Recorder, check, probe, sync, window_of

part = sys.argv[1] if len(sys.argv) > 1 else "recorder"
CLIPS = r"C:\Dev\build\test-recordings-" + part
results = []
def ok(name, good, note=""): results.append(bool(good)); print(("ok      " if good else "PROBLEM ") + name, note, flush=True)
def game(*args): return subprocess.Popen([GAME, "--load", "100", "--cap", "120", "--seconds", "1000", *args], stdout=subprocess.DEVNULL)
def size(path): v = probe(path)[0]["streams"][0]; return v["width"], v["height"]
shutil.rmtree(CLIPS, ignore_errors=True)
running = []

def recorder():
    g = game("--mode", "side", "--beep", "1"); running.append(g)
    w = window_of(g.pid)
    args = ("--window", w, "--process", g.pid, "--name", "Test game", "--folder", CLIPS, "--seconds", 10)
    r = Recorder(*args); running.append(r.p)
    r.wait(["ready", "error"], 15); time.sleep(3)

    began = time.time(); r.send("record start")
    i, e = r.wait(["recording", "record-failed"], 5)
    ok("a recording starts", e and e[0] == "recording", "%.0f ms" % ((time.time() - began) * 1000)); time.sleep(6)
    r.send("save"); j, saved = r.wait(["saved", "save-failed"], 10, i)
    ok("a clip can be saved during it", saved[0] == "saved" and check(saved[1], 9)); time.sleep(6)
    long = time.time() - began; r.send("record stop"); i, e = r.wait(["recorded"], 10, i)
    ok("it is saved when stopped", e and e[3] == "stopped" and check(e[1], round(long - 0.1)), "%s s after %.1f s" % (e[2], long))
    off = sync(e[1]); ok("picture and sound are together", len(off) > 3 and abs(sorted(off)[len(off) // 2]) <= 40, str(off))

    # Another size: a new file, and both are whole.
    g2 = game("--mode", "side", "--resize-at", "8"); running.append(g2)
    r2 = Recorder("--window", window_of(g2.pid), "--process", g2.pid, "--name", "Resized", "--folder", CLIPS, "--seconds", 10); running.append(r2.p)
    r2.wait(["ready"], 15); r2.send("record start"); time.sleep(16)
    r2.send("record stop"); a, one = r2.wait(["recorded"], 10); b, two = r2.wait(["recorded"], 10, a + 1); r2.quit(); g2.kill()
    ok("another picture size carries on in a new file", one and two and one[3] == "next" and two[3] == "stopped" and size(one[1]) != size(two[1]), "%s, %s (was the test window minimized?)" % (one, two))
    ok("both files are whole", one and two and not probe(one[1])[3] and not probe(two[1])[3])

    # The recorder is killed: what it wrote is kept.
    r.send("record start"); i, e = r.wait(["recording"], 5, i); start = time.time(); time.sleep(8)
    left = e[1] + ".recording"; r.p.kill(); r.p.wait(); long = time.time() - start
    ok("a killed recorder leaves its file", os.path.exists(left) and not os.path.exists(e[1]))
    os.environ["CLIPPER_TEST_SOUND_FAILS"] = "5"
    r = Recorder(*args); running.append(r.p); r.wait(["ready"], 15); time.sleep(1)
    info, times, gaps, errors = probe(e[1]) if os.path.exists(e[1]) else (None, [0], [9], "gone")
    ok("the next one keeps it, whole up to the last second or two", times[-1] > long - 2.5 and max(gaps) < 0.018 and not errors, "%.1f of %.1f s %s" % (times[-1], long, errors[:200]))

    # The sound breaks for 5 s in the middle, then the game closes.
    r.send("record start"); i, e = r.wait(["recording"], 5); time.sleep(5)
    before = os.path.getsize(e[1] + ".recording"); time.sleep(3)
    ok("without sound the picture still reaches the disk", os.path.getsize(e[1] + ".recording") > before + 100000)
    time.sleep(4); g.kill(); g.wait()
    i, e = r.wait(["recorded"], 10, i); info, times, gaps, errors = probe(e[1])
    ok("the game closing saves it", e[3] == "closed" and times[-1] > 10 and max(gaps) < 0.018 and not errors, e[2] + " s " + errors[:200])
    r.send("record start"); ok("none starts after that", r.wait(["record-failed"], 5, i)[1]); r.quit()

def tray(quiet=False):
    env = {**os.environ, "CLIPPER_TEST_NAME": "Recording"}; LOG = os.path.join(APP, "agent.log")
    log = lambda: open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else ""
    def wait(pattern, since, timeout):
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(pattern, log()[since:])
            if m: return m
            time.sleep(0.1)
    agent = lambda *a: subprocess.run([os.path.join(APP, "agent.exe"), *a], env=env, timeout=40)
    ini = os.path.join(APP, "settings.ini"); kept = open(ini, encoding="utf-8").read() if os.path.exists(ini) else None
    with open(ini, "w", encoding="utf-8") as f: f.write(f"clip_seconds=10\nclips_folder={CLIPS}\nhotkey=Ctrl+Alt+Shift+F6\nrecord_hotkey=Ctrl+Alt+Shift+F7\nalways_games=fake_game.exe\nsound=0\n" + ("popup=0\nauto_start=0\n" if quiet else ""))
    if os.path.exists(LOG): os.remove(LOG)
    try:
        running.append(subprocess.Popen([os.path.join(APP, "agent.exe"), *(["--monitor", "1"] if quiet else [])], env=env)); time.sleep(2)
        if quiet:                                          # a monitor picked by hand: no game and no focus needed
            ok("the second monitor is recorded", wait("recorder: ready", 0, 15)); time.sleep(3)
            n = len(log()); agent("--record"); ok("Start records and tells you", wait(r"notice: Recording / .*to stop", n, 5)); time.sleep(3)
            n = len(log()); agent("--record"); agent("--record")
            ok("stopping and starting again at once saves the first", wait(r"notice: Recording saved", n, 10) and wait(r"notice: Recording /", n, 5)); time.sleep(3)
            n = len(log()); agent("--record"); ok("and the second one was still running", wait(r"recorder: recorded.*stopped", n, 10))
            agent("--record"); time.sleep(3); agent("--quit")
            files = glob.glob(CLIPS + r"\*\* recording *"); ok("quitting saves the third; every file is finished", len(files) == 3 and all(f.endswith(".mp4") and not probe(f)[3] for f in files), str(len(files)))
            return
        ok("the recording key is ready", wait("record hotkey .* ready", 0, 5))
        n = len(log()); agent("--record"); ok("with nothing to record it says so", wait("Nothing to record", n, 5))
        n = len(log()); g = game("--mode", "borderless"); running.append(g); ok("a game is found", wait("recorder: ready", n, 20)); time.sleep(3)
        n = len(log()); agent("--record"); ok("Start records and tells you", wait(r"notice: Recording / .*to stop", n, 5)); time.sleep(3)

        # Its own recorder only: the one whose parent is the test tray app.
        ask = "(Get-CimInstance Win32_Process -Filter \"Name='recorder.exe' and ParentProcessId=%d\").ProcessId" % running[0].pid
        pid = subprocess.run(["powershell", "-NoProfile", "-Command", ask], capture_output=True, text=True).stdout.strip()
        n = len(log()); subprocess.run(["taskkill", "/F", "/PID", pid], capture_output=True)
        ok("a crashed recorder carries on in a new file", wait("notice: Still recording", n, 20))
        time.sleep(2); ok("and the part before is in the library folder", len(glob.glob(CLIPS + r"\*\* recording *.mp4")) == 1)

        n = len(log()); g2 = game("--mode", "borderless"); running.append(g2); time.sleep(16)
        ok("a second game doesn't end it", "starting recorder" not in log()[n:] and "recorded" not in log()[n:])
        n = len(log()); agent("--record"); ok("Stop saves it and tells you", wait(r"notice: Recording saved / ", n, 10))
        ok("then the second game is recorded", wait("starting recorder", n, 25)); wait("recorder: ready", n, 10); time.sleep(3)
        n = len(log()); agent("--record"); wait("notice: Recording /", n, 5); time.sleep(3)
        n = len(log()); agent("--record"); agent("--record"); time.sleep(4)
        ok("stopping and starting again at once gives a second one that runs on", wait(r"notice: Recording /", n, 5) and "recorder: recorded" in log()[n:])
        n = len(log()); g2.kill(); ok("the game closing saves it and says why", wait(r"Recording saved / .*\s*.*closed", n, 10))
        files = glob.glob(CLIPS + r"\*\* recording *"); ok("every file is finished", len(files) == 4 and all(f.endswith(".mp4") and not probe(f)[3] for f in files), str(len(files)))
        agent("--quit")
    finally:
        if kept is None: os.remove(ini)
        else: open(ini, "w", encoding="utf-8").write(kept)

try: {"recorder": recorder, "tray": tray, "quiet": lambda: tray(True)}[part]()
finally:
    for p in running:
        if p.poll() is None: p.kill()
    shutil.rmtree(CLIPS, ignore_errors=True)
print("ALL OK" if all(results) else "FAILED")
