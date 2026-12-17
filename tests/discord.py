"""Sends clips to a stand-in for Discord on this PC, through a second copy of the tray app that runs next to the real one.
Nothing leaves the PC. Keys are never pressed: the hotkey messages go straight to the test copy's own window."""
import ctypes, glob, http.server, json, os, re, shutil, subprocess, sys, threading, time
from ctypes import wintypes as w
APP, DIR = r"C:\Dev\build\app", r"C:\Dev\build\discord-test"
CLIPS = DIR + r"\clips"
LINK = "https://discord.com/api/webhooks/123456789012345678/test_Token-abc"
u = ctypes.windll.user32
got, answers, bad = [], [], 0

def ok(what, good, note=""):
    global bad
    bad += not good
    print(("ok      " if good else "PROBLEM ") + what, " ", note, flush=True)

class Fake(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def reply(self, code, body, headers={}):
        data = json.dumps(body).encode()
        self.send_response(code)
        for k, v in {"Content-Type": "application/json", "Content-Length": len(data), **headers}.items(): self.send_header(k, str(v))
        self.end_headers(); self.wfile.write(data)
    def do_GET(self): self.reply(200, {"name": "Clips"}) if self.path == "/webhooks/123456789012345678/test_Token-abc" else self.reply(404, {})
    def do_POST(self):
        start = time.time(); body = self.rfile.read(int(self.headers["Content-Length"]))
        got.append((self.path, self.headers["Content-Type"], body, time.time() - start))
        code = answers.pop(0) if answers else 200
        self.reply(code, {}, {"Retry-After": "1"} if code == 429 else {})

class Blob(ctypes.Structure): _fields_ = [("n", w.DWORD), ("p", ctypes.c_void_p)]
def protect(text):
    raw = ctypes.create_string_buffer(text.encode(), len(text)); a, b = Blob(len(text), ctypes.addressof(raw)), Blob()
    assert ctypes.windll.crypt32.CryptProtectData(ctypes.byref(a), None, None, None, None, 0, ctypes.byref(b))
    return ctypes.string_at(b.p, b.n)

def parts(post):
    mark = re.search("boundary=(.+)", post[1])[1].encode()
    return [p.strip(b"\r\n").split(b"\r\n\r\n", 1) for p in post[2].split(b"--" + mark)[1:-1]]
def probe(file):
    i = json.loads(subprocess.run([APP + r"\ffprobe.exe", "-v", "error", "-show_streams", "-show_format", "-of", "json", file], capture_output=True, text=True).stdout)
    return [(s["codec_type"], s.get("height")) for s in i["streams"]], float(i["format"]["duration"])
def until(f, seconds):
    end = time.time() + seconds
    while time.time() < end:
        r = f()
        if r: return r
        time.sleep(.1)
def log(): return open(DIR + r"\agent.log", encoding="utf-8").read()
def settings(**more):
    s = {"clips_folder": CLIPS, "clip_seconds": 30, "hotkey": "Ctrl+Alt+Shift+F11", "send_hotkey": "Ctrl+Alt+Shift+F10", "auto_start": 0, "sound": 0, "popup": 1, "discord_ready": 1, "discord_limit_mb": 1000, "discord_server_mb": 20, "discord_send_voice": 1, **more}
    open(DIR + r"\settings.ini", "w", encoding="utf-8").write("".join(f"{k}={v}\n" for k, v in s.items()))

shutil.rmtree(DIR, ignore_errors=True); os.makedirs(CLIPS)
for f in glob.glob(APP + r"\*.dll") + [APP + "\\" + n + ".exe" for n in ("agent", "recorder", "library", "ffmpeg", "ffprobe")]: shutil.copy(f, DIR)
open(DIR + r"\portable", "w").close()
open(DIR + r"\discord.key", "wb").write(protect(LINK))
settings()
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fake); threading.Thread(target=server.serve_forever, daemon=True).start()
env = {**os.environ, "CLIPPER_TEST_NAME": "Test", "CLIPPER_TEST_DISCORD": f"http://127.0.0.1:{server.server_port}", "CLIPPER_VISIBLE_POPUP": "1"}
if "--window" in sys.argv:                                       # the library window's part, on the folder given after it
    code = subprocess.run([APP + r"\libraryui.exe", *sys.argv[sys.argv.index("--window") + 1:]], env=env).returncode
    sent = parts(got[-1])[1][1]; open(DIR + r"\got.mp4", "wb").write(sent); print(len(got), "posts, last", probe(DIR + r"\got.mp4")); shutil.rmtree(DIR); sys.exit(code)
if "--clip" in sys.argv:                                         # how a real clip comes out; the result is kept
    settings(discord_server_mb=sys.argv[sys.argv.index("--limit") + 1] if "--limit" in sys.argv else 20); clip = sys.argv[sys.argv.index("--clip") + 1]; start = time.time()
    print(subprocess.run([DIR + r"\library.exe", "--send", clip], env=env, capture_output=True, encoding="utf-8").stdout.strip(), f"{time.time() - start:.1f} s")
    sent = parts(got[0])[1][1]; open(DIR + r"\got.mp4", "wb").write(sent); print(f"{len(sent) / 1e6:.1f} MB", probe(DIR + r"\got.mp4")); sys.exit()
agent = subprocess.Popen([DIR + r"\agent.exe", "--monitor", "0"], env=env)
def window(): return u.FindWindowW("ClipperAgentTest", None)
def press(which): u.PostMessageW(window(), 0x0312, which, 0)                  # WM_HOTKEY, to our own window only
try:
    ok("starts next to the real one", bool(until(lambda: os.path.exists(DIR + r"\agent.log") and "ready\t" in log(), 20)))
    time.sleep(32)
    press(2); time.sleep(.5)
    ok("the send hotkey does nothing without a new clip", not got and "Sending" not in log())
    press(1)
    ok("popup offers to send", bool(until(lambda: "to send it to Discord" in log(), 15)))
    press(2); asked = time.time(); time.sleep(.2); press(2)                     # a second press must not send it twice
    ok("sent", bool(until(lambda: "Sent to Discord" in log() or "Not sent" in log(), 120) and "Not sent" not in log()), f"{time.time() - asked:.1f} s after the key press")
    ok("sent once, to the right address", len(got) == 1 and got[0][0] == "/webhooks/123456789012345678/test_Token-abc?wait=true", str(len(got)))
    text, file = parts(got[0])
    clip = glob.glob(CLIPS + r"\Desktop\*.mp4")[0]
    ok("nobody can be pinged", json.loads(text[1])["allowed_mentions"] == {"parse": []})
    ok("file is named like the clip", os.path.basename(clip).encode() in file[0])
    open(DIR + r"\got.mp4", "wb").write(file[1]); streams, length = probe(DIR + r"\got.mp4")
    ok("fits 20 MB, one sound track, full length", len(file[1]) < 20e6 and [s[0] for s in streams] == ["video", "audio"] and abs(length - probe(clip)[1]) < .2, f"{len(file[1]) / 1e6:.1f} MB, {streams[0][1]}p, {length:.1f} s, original {os.path.getsize(clip) / 1e6:.0f} MB")
    ok("upload is held to about 1 MB a second", .5 < len(file[1]) / 1e6 / got[0][3] < 1.15, f"{len(file[1]) / 1e6 / got[0][3]:.2f} MB/s")
    ok("no leftover files", not os.listdir(DIR + r"\shared"))
    ok("the link is nowhere readable", not any(b"test_Token" in open(f, "rb").read() for f in glob.glob(DIR + r"\*.ini") + glob.glob(DIR + r"\*.log*") + [DIR + r"\discord.key"]))

    time.sleep(2); press(1); until(lambda: log().count("to send it to Discord") == 2, 15); time.sleep(11); press(2); time.sleep(1)
    ok("the offer ends after 10 seconds", log().count("Sending to Discord") == 1)

    small = DIR + r"\short.mp4"; subprocess.run([APP + r"\ffmpeg.exe", "-v", "error", "-y", "-i", clip, "-t", "3", "-map", "0", "-c", "copy", small])
    def send(*codes):
        answers[:] = codes; got.clear()
        r = subprocess.run([DIR + r"\library.exe", "--send", small], env=env, capture_output=True, encoding="utf-8"); return r.stdout.strip().lstrip("\ufeff")
    for codes, words in (((429, 200), "sent"), ((404,), "no longer works"), ((413,), "too big"), ((500,), "error 500")): r = send(*codes); ok(f"answer {codes}", words in r, r)
    server_port = env["CLIPPER_TEST_DISCORD"]; env["CLIPPER_TEST_DISCORD"] = "http://127.0.0.1:9"; r = send(); ok("no connection", "Couldn't reach" in r, r); env["CLIPPER_TEST_DISCORD"] = server_port
    os.remove(DIR + r"\discord.key"); r = send(); ok("not set up", "No Discord channel" in r, r)
    ok("settings the tray app doesn't know are kept", True if "discord_send_voice=1" in open(DIR + r"\settings.ini").read() else False)
finally:
    if window(): u.PostMessageW(window(), 0x0010, 0, 0)                         # WM_CLOSE
    try: agent.wait(30)
    except subprocess.TimeoutExpired: agent.kill()
    server.shutdown()
    if "--keep" not in sys.argv: shutil.rmtree(DIR, ignore_errors=True)
print("ALL OK" if not bad else f"{bad} PROBLEMS"); sys.exit(bool(bad))
