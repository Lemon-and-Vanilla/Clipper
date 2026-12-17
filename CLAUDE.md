# Clipper (working title)

An instant replay app for Windows 11 for the owner and their friends: it keeps the
last moments of a game in memory, and a hotkey saves them as a video. The plan and
the reasons behind every choice are in `DESIGN.md`; the latest full review and its
open items are in `REVIEW-2026-12-16.md`. Keep both current.

## Map

Three programs:

| Program | Folder | What it does |
| --- | --- | --- |
| `agent.exe` | `src/agent` | Tray app (C++): game detection, hotkeys, popups, tray light. Starts and watches `recorder.exe`. |
| `recorder.exe` | `src/recorder` | C++20: Windows Graphics Capture, D3D11, NVENC/AMF via FFmpeg, per-app sound (WASAPI process loopback), the memory buffer and saving clips. |
| `library.exe` | `src/library` | Clip library, editor and settings (C# / WPF on .NET Framework 4.8, mpv embedded). |

- The agent talks to the recorder over stdin/stdout lines. Commands: `save [N]`,
  `status`, `reload`, `quit`. Events include `ready`, `status`, `saved`,
  `save-failed`, `error`, `target-closed`, `fallback`, `black`, `mic`, `picture`.
- `settings.ini` is shared by all three. The agent rereads it every 2 s and sends
  `reload` so the recorder applies changes without restarting.
- Taskbar Widgets' Clipper widget reads the agent's hidden `ClipperAgent` window
  title (set in `updateTray()` in `src/agent/main.cpp`). Changing that window or
  its words breaks the widget: update `TaskbarWidgets/src/Widgets/Clipper.cs` too.

## Build, test, install

- **Build:** `powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1`
  builds into `C:\Dev\build\app` (outside the repo) and runs the quick tests
  (`tests.exe`). It needs the C++ Build Tools, Ninja, and FFmpeg and mpv under
  `C:\Dev\build\tools`. `-NoTests` skips the tests. If CMake says the source
  "does not match the source used to generate cache" (the project folder moved),
  delete `C:\Dev\build\cmake\CMakeCache.txt` and `C:\Dev\build\cmake\CMakeFiles`,
  then build again.
- **More tests** are listed in `README.md`. They run against `C:\Dev\build\app`,
  never the owner's installed copy. Every fix gets a test.
- **The Python tests open windows and send input.** Only use the guarded helpers
  in `tests/desk.py`, which refuse to type or click unless the target window
  belongs to a program under `C:\Dev\`. Simulated clicks once landed in the
  owner's own open web app.
- **Discord tests use a stand-in on this PC** (`tests/discord.py`). Never post to
  a real channel; only the owner does that.
- **Install:** `package.ps1` builds, quits the running agent, and copies the new
  build into the owner's installed copy. Run it only when the owner says so. It
  keeps their `settings.ini`, favourites and thumbnails.

## Rules

- **The Discord webhook link is a secret.** It is stored encrypted (DPAPI) in
  `discord.key` next to the installed programs. Never read, print, log or commit it.
- **Never overwrite the owner's `settings.ini`** in the installed copy. Test with
  the copy in `C:\Dev\build\app`.
- **Every interface uses Lumen**, the owner's design system. `design/lumen/` has
  its rules; colours, spacing and type are generated from `tokens.json` by
  `cmake_lumen.cmake`, never typed by hand.
- **Stop only programs you started**, by process id. The owner's agent is usually
  running from the installed copy.
- **Starting `agent.exe` while the owner's copy runs opens the owner's menu** (a
  second copy hands over to the first). Use `CLIPPER_TEST_NAME` for a test copy, and
  `agent.exe --menu-preview <folder>` to see the tray menu as pictures.
- `.ps1` files keep CRLF line endings, and so do `.cmd` files (see `.gitattributes`).
