"""What the real recorder, with sound, costs a game. Switches it on and off during one long game run and compares each
"on" stretch with the "off" stretches around it. Usage: python fps_cost.py [--load 2000] [--cap 0] [--mode borderless] [--rounds 6]"""
import argparse, os, statistics, subprocess, time
from live import Recorder, window_of, GAME
a = argparse.ArgumentParser()
for n, d in (("load", "2000"), ("cap", "0"), ("mode", "borderless")): a.add_argument("--" + n, default=d)
a.add_argument("--rounds", type=int, default=6); a = a.parse_args()
log = r"C:\Dev\build\fps.txt"
game = subprocess.Popen([GAME, "--mode", a.mode, "--load", a.load, "--cap", a.cap, "--seconds", str(a.rounds * 16 + 9), "--log", log], stdout=subprocess.DEVNULL)
now = lambda: time.perf_counter() * 1000
w = window_of(game.pid); time.sleep(3); on, off, rep, cpu = [], [], [], []
def rest(): s = now(); time.sleep(5); off.append((s, now()))
rest()
for _ in range(a.rounds):
    r = Recorder("--window", w, "--process", game.pid, "--name", "fps", "--folder", r"C:\Dev\build\test-clips", "--seconds", 30)
    r.wait(["ready", "error"], 10); time.sleep(0.7)
    c, s = r.cpu(), now(); time.sleep(7); e = now(); cpu.append((r.cpu() - c) / (e - s) * 1000 * 100 / os.cpu_count())
    on.append((s, e)); r.send("status"); time.sleep(0.1)
    v = dict(x.split("=") for x in r.lines[-1][1][1:]); rep.append(100 * int(v["repeated"]) / max(1, int(v["shown"]) + int(v["repeated"])))
    r.quit(); time.sleep(0.5); rest()
game.wait(); t = [float(x) for x in open(log)]
def stats(s, e):
    d = sorted((y - x for x, y in zip(t, t[1:]) if x >= s and y <= e), reverse=True); n = max(1, len(d) // 100)
    return 1000 * len(d) / sum(d), 1000 * n / sum(d[:n])
base, got = [stats(*x) for x in off], [stats(*x) for x in on]
loss = [[100 * (1 - g[k] / ((base[i][k] + base[i + 1][k]) / 2)) for i, g in enumerate(got)] for k in (0, 1)]
print(f"{a.mode}, load {a.load}, cap {a.cap}: {statistics.mean(b[0] for b in base):.1f} fps without the recorder")
for name, l in zip(("average fps", "1% low"), loss): print(f"  {name} loss {statistics.median(l):.1f}% (each: {', '.join(f'{x:.1f}' for x in l)})")
print(f"  repeated frames {statistics.mean(rep):.1f}%, recorder CPU {statistics.mean(cpu):.2f}% of the PC")
