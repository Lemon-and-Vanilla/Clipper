"""Measures how well sound lines up with the picture, at the start of a session and again after --minutes."""
import sys, time, subprocess
from live import *
minutes = float(sys.argv[1]) if len(sys.argv) > 1 else 1
game = subprocess.Popen([GAME, "--mode", "second", "--load", "50", "--beep", "1", "--seconds", "100000", *sys.argv[2:]])
try:
    r = Recorder("--window", window_of(game.pid), "--process", game.pid, "--name", "Sync test", "--folder", r"C:\Dev\build\test-clips", "--seconds", 20)
    r.wait(["ready", "error"], 15)
    began = time.time()
    while True:
        time.sleep(25)
        start = len(r.lines)
        r.send("save")
        _, e = r.wait(["saved", "save-failed"], 20, start)
        r.send("status"); time.sleep(0.2)
        print("%5.1f min" % ((time.time() - began) / 60), "game track", sync(e[1], 1), "mix", sync(e[1], 0), r.lines[-1][1][1:13], flush=True)
        if time.time() - began > minutes * 60: break
        time.sleep(max(0, min(120, minutes * 60 - (time.time() - began) - 25)))
    print("exit", r.quit())
finally: game.kill()
