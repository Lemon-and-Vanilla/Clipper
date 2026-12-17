"""Small helpers for tests that use the real desktop: press keys, click, take screenshots."""
import ctypes, subprocess, time
u = ctypes.windll.user32
u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
class POINT(ctypes.Structure): _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]
u.WindowFromPoint.argtypes = [POINT]
def owner(window):
    pid = ctypes.c_ulong(); u.GetWindowThreadProcessId(window, ctypes.byref(pid))
    h = ctypes.windll.kernel32.OpenProcess(0x1000, False, pid.value); b = ctypes.create_unicode_buffer(1024); n = ctypes.c_ulong(1024)
    ctypes.windll.kernel32.QueryFullProcessImageNameW(ctypes.c_void_p(h), 0, b, ctypes.byref(n)); ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(h))
    return b.value
def mine(window, what):
    """Input goes to whatever window is there, so never send any unless that window belongs to this project."""
    path = owner(window)
    if not path.lower().startswith("c:\\dev\\"): raise SystemExit(f"STOPPED: {what} would have gone to {path or 'an unknown window'}")
def key(*codes):
    mine(u.GetForegroundWindow(), "a key press")
    for c in codes: u.keybd_event(c, 0, 0, 0); time.sleep(0.02)
    for c in reversed(codes): u.keybd_event(c, 0, 2, 0)
def hotkey():                                       # Alt+F8, which Windows hands to the tray app alone
    if not u.FindWindowW("ClipperAgent", None): raise SystemExit("STOPPED: the tray app isn't running")
    for c in (0x12, 0x77): u.keybd_event(c, 0, 0, 0); time.sleep(0.02)
    for c in (0x77, 0x12): u.keybd_event(c, 0, 2, 0)
def click(x, y):
    mine(u.WindowFromPoint(POINT(x, y)), f"a click at {x},{y}")
    u.SetCursorPos(x, y); time.sleep(0.05); u.mouse_event(2, 0, 0, 0, 0); u.mouse_event(4, 0, 0, 0, 0)
def shot(path, x=0, y=0, w=None, h=None):
    w = w or u.GetSystemMetrics(0); h = h or u.GetSystemMetrics(1)
    subprocess.run(["powershell.exe", "-NoProfile", "-Command", f"Add-Type -A System.Drawing,System.Windows.Forms; Add-Type 'using System.Runtime.InteropServices; public class D{{[DllImport(\"user32.dll\")] public static extern bool SetProcessDPIAware();}}'; [void][D]::SetProcessDPIAware(); $b=New-Object Drawing.Bitmap {w},{h}; $g=[Drawing.Graphics]::FromImage($b); $g.CopyFromScreen({x},{y},0,0,$b.Size); $b.Save('{path}')"], check=True)
def menu():
    w = u.FindWindowW("ClipperAgent", None)
    u.PostMessageW(w, 0x8004, 0, 0)
