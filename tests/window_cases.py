"""Recorder cases that need a window to misbehave: one that starts minimized, one that is resized once and then stays
still, and settings changed while recording. Uses a plain test window, not a game. Usage: python window_cases.py"""
import os, re, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(__file__))
from live import Recorder, window_of, probe, check, GAME, APP

WINDOW = r'''
Add-Type -AssemblyName System.Windows.Forms
$case = $args[0]
$f = New-Object Windows.Forms.Form; $f.Text = "Clipper test window"; $f.Width = 640; $f.Height = 400
$f.StartPosition = "Manual"; $f.Left = 40; $f.Top = 40; $f.BackColor = [Drawing.Color]::DarkSlateGray
if ($case -like "*minimized*") { $f.WindowState = "Minimized" }
$t = New-Object Windows.Forms.Timer; $t.Interval = 100; $script:n = 0
$t.Add_Tick({ $script:n++
  if (($script:n -le 100 -or ($case -eq "minimized-then-shown" -and $script:n -le 300)) -and $case -ne "minimized") { $f.BackColor = [Drawing.Color]::FromArgb(($script:n * 20) % 255, 60, 80) }
  if ($script:n -eq 100 -and $case -eq "resize") { $f.Width = 900; $f.Height = 560 }      # then nothing changes
  if ($script:n -eq 100 -and $case -eq "minimized-then-shown") { $f.WindowState = "Normal" }
  if ($script:n -ge 400) { $f.Close() } }.GetNewClosure())
$t.Start(); [Windows.Forms.Application]::Run($f)
'''
CLIPS = r"C:\Dev\build\test-clips"
results = []
def ok(name, good, note=""): results.append(good); print(("ok      " if good else "PROBLEM ") + name, note, flush=True)

def run(case, seconds):
    """Records the test window for a while; returns the recorder's lines and whether it was still running."""
    script = os.path.join(tempfile.mkdtemp(), "window.ps1"); open(script, "w").write(WINDOW)
    win = subprocess.Popen(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script, case])
    try:
        r = Recorder("--window", window_of(win.pid), "--process", win.pid, "--name", "window", "--folder", CLIPS, "--seconds", 30, "--no-audio")
        r.wait(["ready", "error"], 10); end = time.time() + seconds
        while time.time() < end and r.p.poll() is None:
            time.sleep(1)
            try: r.send("status")
            except OSError: break
        alive = r.p.poll() is None
        if alive: r.quit()
        return [l[1] for l in r.lines], alive
    finally:
        win.kill(); shutil.rmtree(os.path.dirname(script), ignore_errors=True)

lines, alive = run("minimized", 12)
ok("no picture is reported", ["picture", "none"] in lines and alive)
lines, alive = run("minimized-then-shown", 22)
ok("and cleared when it appears", ["picture", "none"] in lines and ["picture", "ok"] in lines)
lines, alive = run("resize", 28)
ok("a resize, then a still window, keeps recording", alive and not any(l[0] == "error" for l in lines), str([l for l in lines if l[0] == "error"]))

# A laptop whose first graphics chip has no encoder: Windows' pick is played by a software device, and recording must move to a real chip.
os.environ["CLIPPER_TEST_FIRST_SOFTWARE"] = "1"
lines, alive = run("plain", 8)
del os.environ["CLIPPER_TEST_FIRST_SOFTWARE"]
ok("a first chip without an encoder falls back to another", alive and any(l[0] == "ready" for l in lines) and not any(l[0] == "error" for l in lines), str(lines[:3]))

# The sound breaks down for 4 s: the tray app is told, it comes back by itself, and clips after that are complete.
os.environ["CLIPPER_TEST_SOUND_FAILS"] = "4"
game = subprocess.Popen([GAME, "--mode", "windowed", "--load", "100", "--cap", "60", "--seconds", "60"], stdout=subprocess.DEVNULL)
try:
    r = Recorder("--window", window_of(game.pid), "--process", game.pid, "--name", "sound", "--folder", CLIPS, "--seconds", 10)
    del os.environ["CLIPPER_TEST_SOUND_FAILS"]
    i, _ = r.wait(["sound"], 10); ok("lost sound is reported", i is not None and r.lines[i][1] == ["sound", "stopped"])
    n = len(r.lines); r.send("save"); _, e = r.wait(["saved", "save-failed"], 15, n)
    ok("a clip can still be saved without it", bool(e) and e[0] == "saved" and not probe(e[1])[3], str(e))
    j, _ = r.wait(["sound"], 15, n); ok("and it comes back by itself", j is not None and r.lines[j][1] == ["sound", "ok"])
    n = len(r.lines); r.send("save"); _, e = r.wait(["saved", "save-failed"], 15, n)
    ok("a clip across the gap is saved and plays", bool(e) and e[0] == "saved" and not probe(e[1])[3], str(e))
    time.sleep(8); n = len(r.lines); r.send("save"); _, e = r.wait(["saved", "save-failed"], 15, n)
    ok("clips after that have complete sound", bool(e) and e[0] == "saved" and check(e[1], 10), str(e))
    r.quit()
finally: game.kill()

ini = APP + r"\settings.ini"; kept = open(ini, encoding="utf-8").read() if os.path.exists(ini) else None
game = subprocess.Popen([GAME, "--mode", "windowed", "--load", "300", "--cap", "60", "--seconds", "60"], stdout=subprocess.DEVNULL)
try:
    with open(ini, "w", encoding="utf-8") as f: f.write(re.sub(r"(?m)^clip_seconds=.*\n?", "", kept or "") + "\nclip_seconds=30\n")
    r = Recorder("--window", window_of(game.pid), "--process", game.pid, "--name", "reload", "--folder", CLIPS)
    r.wait(["ready", "error"], 10); time.sleep(25)
    with open(ini, "w", encoding="utf-8") as f: f.write(re.sub(r"(?m)^(clip_seconds|volume_game)=.*\n?", "", kept or "") + "\nclip_seconds=20\nvolume_game=0.5\n")
    r.send("reload"); time.sleep(2)
    n = len(r.lines); r.send("save"); i, e = r.wait(["saved", "save-failed"], 20, n)
    # A clip starts on the keyframe before its cut, so it can run up to a second longer than asked.
    ok("settings apply without a restart", r.p.poll() is None and e and e[0] == "saved" and 19.5 <= float(e[2]) <= 21.2, str(e))
    r.quit()
finally:
    game.kill()
    if kept is None: os.remove(ini)
    else: open(ini, "w", encoding="utf-8").write(kept)
    shutil.rmtree(CLIPS, ignore_errors=True)
print("ALL OK" if all(results) else "FAILED")
