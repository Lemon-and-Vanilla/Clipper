"""A program that plays music and also launches the game, like a browser starting Roblox. The music must land in
"Everything else" only, and the game's beeps in "Game" only."""
import array, math, os, struct, subprocess, sys, tempfile, time, wave
if len(sys.argv) > 1 and sys.argv[1] == "music":
    import winsound
    winsound.PlaySound(sys.argv[2], winsound.SND_FILENAME); sys.exit()
from live import Recorder, window_of, GAME, FF
OUT = r"C:\Dev\build\test-clips"
tone = os.path.join(tempfile.gettempdir(), "clip-tone.wav")
with wave.open(tone, "wb") as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
    w.writeframes(b"".join(struct.pack("<h", int(600 * math.sin(2 * math.pi * 3217 * i / 48000))) for i in range(48000 * 25)))
music = subprocess.Popen([sys.executable, __file__, "music", tone])
game = subprocess.Popen([GAME, "--mode", "second", "--load", "200", "--cap", "120", "--beep", "1", "--seconds", "20"], stdout=subprocess.DEVNULL)
r = Recorder("--window", window_of(game.pid), "--process", game.pid, "--name", "Launcher test", "--folder", OUT, "--seconds", 10)
r.wait(["ready", "error"], 10); time.sleep(12); r.send("save"); _, line = r.wait(["saved", "save-failed"], 10); r.quit(); game.kill(); music.kill()
def level(track, hz):                       # how much of one pitch a track holds, in dB
    b = subprocess.run([os.path.join(FF, "ffmpeg.exe"), "-v", "error", "-ss", "1", "-t", "8", "-i", line[1], "-map", f"0:a:{track}", "-ac", "1", "-ar", "16000", "-f", "f32le", "-"], capture_output=True).stdout
    a = array.array("f"); a.frombytes(b); best = 0
    for s in range(0, len(a) - 800, 800):   # 50 ms pieces, so short beeps count too
        c = sum(x * math.cos(2 * math.pi * hz * i / 16000) for i, x in enumerate(a[s:s + 800])); d = sum(x * math.sin(2 * math.pi * hz * i / 16000) for i, x in enumerate(a[s:s + 800]))
        best = max(best, math.hypot(c, d) / 400)
    return 20 * math.log10(max(best, 1e-6))
BEEP = 1000
print("levels in dB:      music   beep")
got = {}
for t, n in ((1, "Game"), (3, "Voice chat"), (4, "Everything else")): got[n] = level(t, 3217), level(t, BEEP); print(f"  {n:16s} {got[n][0]:6.0f} {got[n][1]:6.0f}")
good = got["Everything else"][0] > -45 and got["Game"][0] < got["Everything else"][0] - 25 and got["Game"][1] > -50 and got["Everything else"][1] < got["Game"][1] - 25
print("ALL OK" if good else "PROBLEM"); sys.exit(not good)
