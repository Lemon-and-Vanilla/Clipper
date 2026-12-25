# Clipper (working title)

An instant replay app for Windows 11. It keeps the last moments of your game in memory, and a hotkey saves them as a video. The plan and the reasons behind it are in [DESIGN.md](DESIGN.md). Privacy: [PRIVACY.md](PRIVACY.md). Code signing: [CODE_SIGNING_POLICY.md](CODE_SIGNING_POLICY.md).

## Using it

1. Run `package.ps1`. It builds everything and puts a ready-to-use copy in `C:\Dev\Clipper`.
2. Start `C:\Dev\Clipper\agent.exe`. An icon appears in the tray.
3. Play a game. The icon's dot turns green while it records.
4. Press `Alt+F8` to save the last 30 seconds.
5. For a longer video, press `Alt+F7` to start recording and again to stop. The tray menu has a button for it too.

Click the tray icon for the menu, clips and settings.

## What's in here

| Folder | Contents |
|---|---|
| `src/agent` | Tray app: hotkey, game detection, popup, and restarting the recorder |
| `src/recorder` | Screen and sound capture, the memory buffer, and writing clips |
| `src/library` | Clip library, editor and settings (C#) |
| `src/common` | Code shared by the tray app and recorder |
| `tests` | Automated tests |
| `design/lumen` | The Lumen design system. Colors are generated from `tokens.json`. |
| `spikes` | Early test programs. `fake_game` is still used by the tests. |

Build output goes to `C:\Dev\build`, outside the repo.

## Tests

| Command | What it checks |
|---|---|
| `build.ps1` | Builds, then runs the quick tests |
| `librarytests.exe <clip with five tracks> <work folder>` | Trimming, mixing and size fitting on a real clip |
| `python tests/live.py` | Records a test game and inspects the clips |
| `python tests/failures.py` | Crashes, freezes, blocked windows, missing drives |
| `tests\LibraryUi.cs` (built as `libraryui.exe`) | The whole library window, on copies of clips, without touching the mouse or sound. Make the clips first with `tests/ui_clips.sh <recorded clip> <any video>`, then run `python tests/discord.py --window C:\Dev\build\test-ui C:\Dev\build\shots`. Put `settings.ini.saved` back afterwards. |
| `python tests/sync.py 40` | Sound and picture stay together for 40 minutes |
| `python tests/launcher.py` | A browser that launched the game keeps its own sound track |
| `python tests/window_cases.py` | A window that starts minimized, a resize followed by a still picture, sound that breaks down and comes back, and settings changed while recording |
| `python tests/first_run.py` | The first start says hello once |
| `python tests/discord.py` | Sending clips to a channel, against a stand-in for Discord on this PC |
| `python tests/fps_cost.py` | FPS lost to the replay; with `--record <folder>`, what a long recording adds |
| `python tests/recording.py recorder`, `quiet` or `tray` | Long recordings: start and stop, clips meanwhile, a new picture size, a crash, the game closing. Only `tray` takes over the main screen |
| `python tests/ending.py` | A game closes and another opens inside the minute: the menu still saves the first game's ending. Quit the owner's tray app first only if you want to see the menu; this runs its own test copy |
| `python tests/updates.py` | Installing, updating from a stand-in for GitHub, and uninstalling a test copy. Run `package.ps1 -Release` first (or set `CLIPPER_TEST_RELEASE` to a folder made with `-ReleaseFolder` and `-KeyFolder`, which skips the real key; one check, "signed with the key built into Clipper", then fails on purpose). |

The Python tests open windows and move the mouse, so don't use the PC while they run. They only send input to their own windows.

## Releasing a new version

1. Raise the number in `version.txt` (for example `1.0.0` to `1.1.0`).
2. Run `package.ps1 -Release`. It makes `C:\Dev\build\release\Clipper-Setup.exe` and signs it with the owner's update key, which gives `Clipper-Setup.exe.sig`.
3. On GitHub, make a release with the tag `v1.1.0` and attach both files, named exactly `Clipper-Setup.exe` and `Clipper-Setup.exe.sig`.

The signature covers the version as well as the file, so the tag must be exactly `v` plus the number in `version.txt`, and an old signed Setup.exe can't be passed off under a newer tag. Installed copies only install an update whose signature matches the key built into them (`UpdateKey` in `src/library/Updates.cs`). The key itself is in a "Clipper Key" folder in the owner's user folder, made by `signing-key.ps1 -New`, and only works for that Windows account on that PC. If that PC is reset, `signing-key.ps1 -Restore <backup file>` puts it back from the password-protected backup. Without it, installed copies can't be updated.

Installed copies find it within a day. A release is public: only the owner publishes one.

## If something goes wrong

Look at `agent.log`, `recorder.log` and `library.log` next to the programs.
