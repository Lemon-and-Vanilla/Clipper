"""The very first start says hello once and never again. Runs a test copy in its own folder. Usage: python first_run.py"""
import glob, os, shutil, subprocess, sys, time
APP, DIR = r"C:\Dev\build\app", r"C:\Dev\build\first-run-test"
env = {**os.environ, "CLIPPER_TEST_NAME": "FirstRun"}
bad = 0
def ok(what, good):
    global bad
    bad += not good
    print(("ok      " if good else "PROBLEM ") + what, flush=True)
def start():
    """Starts and quits the tray app; returns what it logged."""
    p = subprocess.Popen([DIR + r"\agent.exe"], env=env)
    try: time.sleep(3); subprocess.run([DIR + r"\agent.exe", "--quit"], env=env, timeout=40); p.wait(10)
    finally: p.kill()                                         # never left running, holding the owner's hotkey
    text = open(DIR + r"\agent.log", encoding="utf-8").read(); os.remove(DIR + r"\agent.log"); return text
shutil.rmtree(DIR, ignore_errors=True); os.makedirs(DIR)
try:
    for f in glob.glob(APP + r"\*.dll") + [APP + r"\agent.exe"]: shutil.copy(f, DIR)      # no recorder: nothing on this PC gets recorded
    open(DIR + r"\portable", "w").close()                     # keeps its settings in this folder
    ok("the first start says where Clipper is", "Clipper is running" in start())
    ok("and writes its settings", os.path.exists(DIR + r"\settings.ini"))
    ok("the next start doesn't", "Clipper is running" not in start())
finally: shutil.rmtree(DIR, ignore_errors=True)
print("ALL OK" if not bad else f"{bad} PROBLEMS"); sys.exit(bool(bad))
