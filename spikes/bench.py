"""Measures what the recorder costs a game.

One long fake-game run, with each recorder setup switched on and off in turn. Every "on" stretch is compared
with the "off" stretches right before and after it, so slow drifts in the GPU cancel out.

  python bench.py --mode second --load 2000 --rounds 4 "--stage capture" "--stage convert" ""
"""
import argparse, os, random, re, statistics, subprocess, time

BIN = r"C:\Dev\build\m0\bin"
ap = argparse.ArgumentParser()
ap.add_argument("--mode", default="second")
ap.add_argument("--load", default="2000")
ap.add_argument("--cap", default="0")
ap.add_argument("--rounds", type=int, default=4)
ap.add_argument("--on", type=float, default=6)
ap.add_argument("--off", type=float, default=4)
ap.add_argument("configs", nargs="+")
a = ap.parse_args()

total = int(a.rounds * len(a.configs) * (a.on + a.off + 2.5) + a.off + 6)
log = os.path.join(BIN, "..", "times.txt")
game = subprocess.Popen([os.path.join(BIN, "fake_game.exe"), "--mode", a.mode, "--load", a.load, "--cap", a.cap,
                         "--seconds", str(total), "--log", log], stdout=subprocess.DEVNULL)
time.sleep(3)
now = lambda: time.perf_counter() * 1000          # same clock as QueryPerformanceCounter
runs, offs = [], []

def off():
    s = now(); time.sleep(a.off); offs.append((s, now()))

random.seed(1)
off()
for _ in range(a.rounds):
    for cfg in random.sample(a.configs, len(a.configs)):
        out = subprocess.run([os.path.join(BIN, "capture_spike.exe"), *([] if "--monitor" in cfg else ["--exe", "fake_game.exe"]), "--seconds", str(int(a.on)),
                              "--no-luma", *cfg.split()], capture_output=True, text=True).stdout
        m = re.search(r"phase:\s+([\d.]+) ([\d.]+)", out)
        g = re.search(r"delivered: ([\d.]+)", out)
        f = re.search(r"\((\d+) new, (\d+) repeats", out)
        if not m: print("recorder failed:", cfg, out); continue
        runs.append((cfg, float(m[1]), float(m[2]), int(f[2]) / (int(f[1]) + int(f[2])) * 100, len(offs), float(g[1])))
        time.sleep(0.3)
        off()
game.wait()
t = [float(x) for x in open(log)]

def stats(s, e):
    s, e = s + 500, e - 200
    d = sorted((y - x for x, y in zip(t, t[1:]) if x >= s and y <= e), reverse=True)
    n = max(1, len(d) // 100)
    return 1000 * len(d) / sum(d), 1000 * n / sum(d[:n])

base = [stats(*o) for o in offs]
print(f"baseline: {statistics.mean(b[0] for b in base):.1f} fps (runs vary by {statistics.pstdev([b[0] for b in base]):.1f}), "
      f"1% low {statistics.mean(b[1] for b in base):.1f}")
for cfg in a.configs:
    loss, low, rep, got = [], [], [], []
    for c, s, e, r, i, d in runs:
        if c != cfg: continue
        on = stats(s, e)
        before, after = base[i - 1], base[i]
        loss.append(100 * (1 - on[0] / ((before[0] + after[0]) / 2)))
        low.append(100 * (1 - on[1] / ((before[1] + after[1]) / 2)))
        rep.append(r); got.append(d)
    if loss:
        print(f"{cfg or '(default)':34s} fps loss {statistics.mean(loss):5.1f}% (each: {', '.join(f'{x:.1f}' for x in loss)}) | "
              f"1% low loss {statistics.mean(low):5.1f}% | repeats {statistics.mean(rep):4.1f}% | got {statistics.mean(got):.0f}/s")
