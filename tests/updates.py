"""Installs, updates and uninstalls a test copy, against a stand-in for GitHub on this PC. Nothing leaves the PC.
Needs package.ps1 -Release first (it makes C:\\Dev\\build\\release\\Clipper-Setup.exe).
The test copy has its own name, folders and registry values, so the real Clipper is never touched. Keys are never pressed."""
import ctypes, hashlib, re, http.server, json, os, shutil, subprocess, sys, threading, time, winreg

SETUP = os.environ.get("CLIPPER_TEST_RELEASE", r"C:\Dev\build\release") + r"\Clipper-Setup.exe"      # a release made with package.ps1 -ReleaseFolder
DIR = r"C:\Dev\build\update-test"
FOLDER = DIR + r"\Programs\Clipper"
NAME = "ClipperUpdTest"                                            # "Clipper" + CLIPPER_TEST_NAME
VERSION = open(r"C:\Dev\build\app\version.txt").read().strip()
u = ctypes.windll.user32
bad = 0
release = {"on": False, "asked": 0, "tag": "v" + VERSION, "url": None, "digest": None, "sig": "good"}
SUM = "sha256:" + hashlib.sha256(open(SETUP, "rb").read()).hexdigest()
KEY = DIR + r"\key"

def ok(what, good, note=""):
    global bad
    bad += not good
    print(("ok      " if good else "PROBLEM ") + what, " ", note, flush=True)

class Fake(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def do_GET(self):
        port = self.server.server_port
        if self.path == "/repos/Lemon-and-Vanilla/Clipper/releases/latest":
            release["asked"] += 1
            if not release["on"]: return self.answer(404, b"{}")
            return self.answer(200, json.dumps({"tag_name": release["tag"], "assets": [
                {"name": "notes.txt", "browser_download_url": f"http://127.0.0.1:{port}/nothing"},
                {"name": "Clipper-Setup.exe", "browser_download_url": release["url"] or f"http://127.0.0.1:{port}/download", "digest": release["digest"] or SUM}]
                + ([{"name": "Clipper-Setup.exe.sig", "browser_download_url": f"http://127.0.0.1:{port}/sig"}] if release["sig"] != "missing" else [])}).encode())
        if self.path == "/sig": return self.answer(200, open(KEY + {"good": r"\setup.exe.sig", "replay": r"\replay.exe.sig"}.get(release["sig"], r"\other.txt.sig"), "rb").read(), "text/plain")
        if self.path == "/download":                               # GitHub sends downloads on to another address
            self.send_response(302); self.send_header("Location", "/files/setup"); self.send_header("Content-Length", "0"); self.end_headers(); return
        if self.path == "/files/setup" and release.get("cut"):     # the connection drops half way through
            body = open(KEY + r"\setup.exe", "rb").read()
            self.send_response(200); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body[:len(body) // 2]); self.wfile.flush(); self.close_connection = True; return
        if self.path == "/files/setup": return self.answer(200, open(KEY + r"\setup.exe", "rb").read(), "application/octet-stream")
        self.answer(404, b"")
    def answer(self, code, body, kind="application/json"):
        self.send_response(code); self.send_header("Content-Type", kind); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)

def until(f, seconds):
    end = time.time() + seconds
    while time.time() < end:
        r = f()
        if r: return r
        time.sleep(.2)
def log():
    try: return open(FOLDER + r"\agent.log", encoding="utf-8").read()
    except OSError: return ""
def ours(name):                                                    # processes running from the test folder
    out = subprocess.run(["powershell", "-NoProfile", "-Command", f"Get-Process {name} -ErrorAction SilentlyContinue | Where-Object {{ $_.Path -like '{FOLDER}\\*' }} | ForEach-Object {{ $_.Id }}"], capture_output=True, text=True).stdout.split()
    return [int(x) for x in out]
def value(key, name):
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k: return winreg.QueryValueEx(k, name)[0]
    except OSError: return None
RUN, UNINSTALL = r"Software\Microsoft\Windows\CurrentVersion\Run", r"Software\Microsoft\Windows\CurrentVersion\Uninstall" + "\\" + NAME

shutil.rmtree(DIR, ignore_errors=True); os.makedirs(FOLDER)
# Portable, so the test copy keeps its settings in its own folder, never in the real data folder. Nothing records by itself.
open(FOLDER + r"\portable", "w").close()
open(FOLDER + r"\settings.ini", "w").write(f"auto_start=0\nclips_folder={DIR}\\clips\nhotkey=Ctrl+Alt+Shift+F11\nsound=0\n")
open(FOLDER + r"\discord.key", "wb").write(b"stand-in")         # must survive an update untouched
# A key of the test's own, made like the owner's: the setup signed with it, and another file signed to get a wrong signature.
def sign_tool(*a): subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "signing-key.ps1"), *a, "-Folder", KEY], check=True, capture_output=True)
sign_tool("-New", "-NoBackup"); shutil.copy(SETUP, KEY + r"\setup.exe"); open(KEY + r"\other.txt", "w").write("not the setup")
shutil.copy(SETUP, KEY + r"\replay.exe")
sign_tool("-Sign", KEY + r"\setup.exe", "-Version", VERSION); sign_tool("-Sign", KEY + r"\other.txt", "-Version", VERSION)
sign_tool("-Sign", KEY + r"\replay.exe", "-Version", "0.0.5")      # the same setup, signed long ago for an old version
# The real release must be signed with the owner's key, the one built into Clipper.
built_in = re.search(r'UpdateKey = "([^"]+)"', open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "library", "Updates.cs"), encoding="utf-8").read())[1]
open(DIR + r"\built-in-key.xml", "w").write(built_in)
check = subprocess.run(["powershell", "-NoProfile", "-Command", "Add-Type -A System.Core; $r = New-Object Security.Cryptography.RSACng; $r.FromXmlString([IO.File]::ReadAllText($env:K)); "
    "$r.VerifyData([byte[]]([Text.Encoding]::UTF8.GetBytes(\"Clipper-Setup $env:V`n\") + [IO.File]::ReadAllBytes($env:F)), [Convert]::FromBase64String([IO.File]::ReadAllText($env:F + '.sig')), [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pss)"],
    env={**os.environ, "K": DIR + r"\built-in-key.xml", "F": SETUP, "V": VERSION}, capture_output=True, text=True)
check = (check.stdout + check.stderr).strip()
ok("the release is signed with the key built into Clipper, for this version", check == "True", (check + " (if False: package.ps1 -Release hasn't been run since the signing changed)")[:200])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fake); threading.Thread(target=server.serve_forever, daemon=True).start()
env = {**os.environ, "CLIPPER_TEST_NAME": "UpdTest", "CLIPPER_TEST_UPDATES": f"http://127.0.0.1:{server.server_port}",
       "LOCALAPPDATA": DIR + r"\local", "APPDATA": DIR + r"\roaming",
       "CLIPPER_TEST_UPDATE_KEY": KEY + r"\update-key-public.xml"}
def library(*args): return subprocess.run([FOLDER + r"\library.exe", *args], env=env, capture_output=True, encoding="utf-8").stdout.strip().lstrip("\ufeff")
try:
    r = subprocess.run([SETUP, "--to", FOLDER, "--yes"], env=env, timeout=180)
    ok("installs", r.returncode == 0 and open(FOLDER + r"\version.txt").read().strip() == VERSION and os.path.exists(FOLDER + r"\uninstall.exe"))
    ok("starts with Windows, the way Settings expects", value(RUN, NAME) == f'"{FOLDER}\\agent.exe"', str(value(RUN, NAME)))
    ok("Start menu entry", os.path.exists(DIR + r"\roaming\Microsoft\Windows\Start Menu\Programs\ClipperUpdTest.lnk"))
    ok("listed in Installed apps", value(UNINSTALL, "DisplayVersion") == VERSION and value(UNINSTALL, "UninstallString") == f'"{FOLDER}\\uninstall.exe" --uninstall')
    ok("and it's running", bool(until(lambda: ours("agent"), 15)) and "installed games found" in log())
    ok("the open-source notices come along", all(os.path.getsize(FOLDER + "\\licenses\\" + f) > 1000 for f in ("NOTICES.txt", "GPL-2.0.txt", "GPL-3.0.txt", "LGPL-3.0.txt")))
    ok("its settings were kept", "Ctrl+Alt+Shift+F11" in open(FOLDER + r"\settings.ini").read())

    ok("no release yet: no update", library("--check-update") == "none")
    ok("the tray app asked too", bool(until(lambda: release["asked"] >= 2, 15)) and "available" not in log())
    open(FOLDER + r"\version.txt", "w").write("0.0.1")             # pretend this copy is old
    release["on"] = True
    ok("a newer release is found", library("--check-update") == "update\t" + VERSION)
    open(FOLDER + r"\version.txt", "w").write(VERSION + ".0")
    ok("the same version is not an update", library("--check-update") == "none")
    open(FOLDER + r"\version.txt", "w").write("0.9.0"); release["tag"] = "v0.10.0"
    ok("versions are compared as numbers: 0.10 is newer than 0.9", library("--check-update") == "update\t0.10.0")
    release["tag"] = "v1.0/../../x"
    ok("a strange version is ignored", library("--check-update") == "none")
    release["tag"] = "v" + VERSION; open(FOLDER + r"\version.txt", "w").write("0.0.1")
    release["url"] = "http://example.invalid/Clipper-Setup.exe"
    r = library("--download-update"); ok("a download from anywhere else is refused", r.startswith("download-failed\t") and "GitHub" in r, r)
    release["url"] = None; release["digest"] = "sha256:" + "0" * 64
    r = library("--download-update"); ok("a download that doesn't match GitHub's checksum is refused", r.startswith("download-failed\t") and "match" in r, r)
    release["digest"] = None
    release["sig"] = "missing"; r = library("--download-update"); ok("an unsigned version is refused", r.startswith("download-failed\t") and "isn't signed" in r, r)
    release["sig"] = "bad"; r = library("--download-update"); ok("a version signed wrongly is refused", r.startswith("download-failed\t") and "update key" in r, r)
    release["sig"] = "replay"; r = library("--download-update"); ok("an old signed setup under a newer version is refused", r.startswith("download-failed\t") and "update key" in r, r)
    release["sig"] = "good"; release["cut"] = True
    r = library("--download-update"); ok("a download cut short is refused", r.startswith("download-failed\t"), r)
    release["cut"] = False

    k32 = ctypes.windll.kernel32; k32.CreateFileW.restype = ctypes.c_void_p
    lock = k32.CreateFileW(FOLDER + r"\ffprobe.exe", 0x80000000, 0, None, 3, 0, None)    # held with no sharing: it can't be moved
    before = open(FOLDER + r"\agent.exe", "rb").read()
    r = subprocess.run([SETUP, "--update", FOLDER, "--yes"], env=env, timeout=180)
    k32.CloseHandle(ctypes.c_void_p(lock))
    ok("a failed update puts everything back and starts Clipper again", r.returncode == 1 and open(FOLDER + r"\version.txt").read().strip() == "0.0.1"
       and open(FOLDER + r"\agent.exe", "rb").read() == before and not [f for f in os.listdir(FOLDER) if f.endswith(".replaced") or f == ".new"] and bool(until(lambda: ours("agent"), 15)),
       f"code {r.returncode}, version {open(FOLDER + r'\version.txt').read().strip()}, same agent {open(FOLDER + r'\agent.exe', 'rb').read() == before}, left {[f for f in os.listdir(FOLDER) if f.endswith('.replaced') or f == '.new']}, running {ours('agent')}")

    old = ours("agent")
    subprocess.run([FOLDER + r"\agent.exe", "--quit"], env=env, timeout=40)
    subprocess.Popen([FOLDER + r"\agent.exe"], env=env)            # a fresh start checks after 3 s in tests
    ok("the tray app sees it", bool(until(lambda: f"version {VERSION} is available" in log(), 20)), log()[-300:])
    subprocess.run([FOLDER + r"\agent.exe", "--quit"], env=env, timeout=40)
    os.remove(FOLDER + r"\agent.log"); subprocess.Popen([FOLDER + r"\agent.exe", "--monitor", "0"], env=env)     # a monitor picked by hand
    ready = until(lambda: "ready\t" in log() and "is available" in log(), 20)      # the log starts afresh with each start
    subprocess.run([FOLDER + r"\agent.exe", "--update-now"], env=env)
    ok("no update while a monitor picked by hand is recorded", bool(ready) and bool(until(lambda: "Update after recording" in log(), 10)) and "Downloading" not in log() and open(FOLDER + r"\version.txt").read().strip() == "0.0.1")
    subprocess.run([FOLDER + r"\agent.exe", "--quit"], env=env, timeout=40)
    os.remove(FOLDER + r"\agent.log"); subprocess.Popen([FOLDER + r"\agent.exe"], env=env); until(lambda: "is available" in log() and "ready\t" not in log(), 20)
    old = ours("agent")
    subprocess.run([FOLDER + r"\agent.exe", "--update-now"], env=env)
    started = time.time()
    ok("it downloads, installs and starts again", bool(until(lambda: ours("agent") and ours("agent") != old and open(FOLDER + r"\version.txt").read().strip() == VERSION, 120)),
       f"{time.time() - started:.0f} s")
    ok("the update left settings and the Discord link alone", "Ctrl+Alt+Shift+F11" in open(FOLDER + r"\settings.ini").read() and open(FOLDER + r"\discord.key", "rb").read() == b"stand-in"
       and os.path.exists(FOLDER + r"\portable"))
    ok("no download left in the way", not [f for f in os.listdir(os.environ["TEMP"]) if f.endswith(".partial") and f.startswith("Clipper-Setup")])

    env2 = {**env, "CLIPPER_TEST_UPDATES": "http://127.0.0.1:9"}
    r = subprocess.run([FOLDER + r"\library.exe", "--check-update"], env=env2, capture_output=True, encoding="utf-8").stdout.strip()
    ok("no connection: says so", r.startswith("check-failed\t"), r)

    os.makedirs(DIR + r"\elsewhere"); open(DIR + r"\elsewhere\keep.txt", "w").write("x")
    r = subprocess.run([FOLDER + r"\uninstall.exe", "--uninstall", DIR + r"\elsewhere", "--yes"], env=env, timeout=60)
    ok("uninstall refuses a folder without Clipper in it", r.returncode == 1 and os.path.exists(DIR + r"\elsewhere\keep.txt") and ours("agent"))
    # A second copy of Clipper (a build folder, say) being uninstalled must leave this install's entries alone.
    os.makedirs(DIR + r"\decoy"); shutil.copy(FOLDER + r"\uninstall.exe", DIR + r"\decoy\uninstall.exe"); shutil.copy(FOLDER + r"\ffprobe.exe", DIR + r"\decoy\agent.exe")
    r = subprocess.run([DIR + r"\decoy\uninstall.exe", "--uninstall", DIR + r"\decoy", "--yes"], env=env, timeout=120)
    ok("uninstalling another copy leaves this install's entries", r.returncode == 0 and value(RUN, NAME) == f'"{FOLDER}\\agent.exe"' and value(UNINSTALL, "DisplayVersion") == VERSION and os.path.exists(FOLDER + r"\agent.exe"), str(r.returncode))
    r = subprocess.run([FOLDER + r"\uninstall.exe", "--uninstall", "--yes"], env=env, timeout=120)
    ok("uninstalls", r.returncode == 0 and bool(until(lambda: not os.path.exists(FOLDER + r"\uninstall.exe"), 15)) and not ours("agent")
       and not [f for f in os.listdir(FOLDER) if f.endswith((".exe", ".dll"))], str(os.listdir(FOLDER) if os.path.exists(FOLDER) else "folder gone"))
    ok("and keeps the settings", os.path.exists(FOLDER + r"\settings.ini"))
    ok("and cleans up after itself", value(RUN, NAME) is None and value(UNINSTALL, "DisplayName") is None
       and not os.path.exists(DIR + r"\roaming\Microsoft\Windows\Start Menu\Programs\ClipperUpdTest.lnk"))
finally:
    for pid in ours("agent") + ours("library") + ours("recorder"): subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True)
    for key, name in ((RUN, NAME),):                               # never leave a test value behind, even after a failure
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key, 0, winreg.KEY_SET_VALUE) as k: winreg.DeleteValue(k, name)
        except OSError: pass
    try: winreg.DeleteKey(winreg.HKEY_CURRENT_USER, UNINSTALL)
    except OSError: pass
    server.shutdown()
    time.sleep(1); shutil.rmtree(DIR, ignore_errors=True)
print("ALL OK" if not bad else f"{bad} PROBLEMS"); sys.exit(bool(bad))
