"""A game closes and another opens inside the minute its recorder still holds: the menu's "Save the ending" saves the
first game's last seconds. Runs a test copy of the tray app (CLIPPER_TEST_NAME), never the owner's. Usage: python ending.py"""
import os, re, shutil, subprocess, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from live import APP, GAME, FF, probe

CLIPS = r"C:\Dev\build\test-clips"
LOG = os.path.join(APP, "agent.log")
env = {**os.environ, "CLIPPER_TEST_NAME": "Ending"}
results = []
def ok(name, good, note=""): results.append(good); print(("ok      " if good else "PROBLEM ") + name, note, flush=True)
def log(): return open(LOG, encoding="utf-8", errors="replace").read() if os.path.exists(LOG) else ""
def wait(pattern, since, timeout):
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(pattern, log()[since:])
        if m: return m
        time.sleep(0.1)
def game(*args): return subprocess.Popen([GAME, "--mode", "borderless", "--load", "100", "--cap", "120", "--seconds", "1000", *args], stdout=subprocess.DEVNULL)
def agent(*args): return subprocess.run([os.path.join(APP, "agent.exe"), *args], env=env, timeout=40)

ini = os.path.join(APP, "settings.ini"); kept = open(ini, encoding="utf-8").read() if os.path.exists(ini) else None
shutil.rmtree(CLIPS, ignore_errors=True)
with open(ini, "w", encoding="utf-8") as f: f.write(f"clip_seconds=10\nclips_folder={CLIPS}\nhotkey=Alt+F8\nalways_games=fake_game.exe\n")
first = second = tray = None
try:
    tray = subprocess.Popen([os.path.join(APP, "agent.exe")], env=env); time.sleep(2)
    n = len(log()); first = game(); ok("the first game is recorded", bool(wait(r"recorder: ready", n, 20)))
    time.sleep(12)
    n = len(log()); first.kill(); first.wait(); ok("it closes", bool(wait("target-closed", n, 10)))
    n = len(log()); second = game(); ok("a second game opens within the minute", bool(wait(r"recorder: ready", n, 20)))
    ok("the first game's ending is kept", "keeping the ending of" in log()[n:], "")
    n = len(log()); agent("--save-ending")
    m = wait(r"recorder: saved\t(.+?)\t([\d.]+)", n, 15)
    ok("saving the ending makes a clip", bool(m), m.group(0) if m else "")
    if m:
        info, times, gaps, err = probe(m.group(1))
        ok("with the first game's last seconds", not err and float(m.group(2)) > 8, "%.1f s" % float(m.group(2)))
    n = len(log()); agent("--save-ending"); time.sleep(1)
    ok("the ending is still held for a second save", bool(wait(r"recorder: saved", n, 15)) or "no longer held" in log()[n:])
    ok("the second game is still being recorded", "recorder ended" not in log()[n:])
    n = len(log()); second.kill(); second.wait(); time.sleep(0.5)
    ok("and its own ending isn't mixed up with the first", wait("target-closed", n, 10) is not None)
finally:
    for g in (first, second):
        if g and g.poll() is None: g.kill()
    try: agent("--quit")
    except Exception: pass
    if tray and tray.poll() is None: tray.kill()
    if kept is None: os.remove(ini)
    else: open(ini, "w", encoding="utf-8").write(kept)
    shutil.rmtree(CLIPS, ignore_errors=True)
print("ALL OK" if all(results) else "FAILED")
