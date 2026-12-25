# Clipping Software: Design Document

Version 1 plan, 13 December 2026. Status: milestones 1 to 4 are built and pass their automated tests. Real games still need testing, and milestone 5 hasn't started. The app's working title is Clipper.

## 1. What we're building

A Windows app that sits in the tray, notices when you start a game, and keeps the last 30 seconds in memory. Press a hotkey and those 30 seconds become a video file. You then trim it, balance the audio, and paste it into Discord.

Two goals outrank everything else, because they are what OBS and SteelSeries Moments got wrong for you:

1. **You can't feel it running.** No noticeable FPS loss or stutter.
2. **It never fails silently.** If it isn't recording, you know before you press the hotkey, not after.

When a feature conflicts with either goal, the feature loses.

### Your decisions

| Topic | Decision |
|---|---|
| Users | You and friends |
| Capture mode | Instant replay, and recordings you start and stop yourself (added 23 December 2026) |
| Targets | Auto-detected game, whole monitor, or a chosen window |
| Clip length | 30 seconds by default, adjustable |
| Quality | Native resolution, 60 fps |
| Audio | Separate tracks for game, mic, voice chat, and everything else |
| Mic | Always recorded, on its own track |
| When it runs | Automatically with games; a manual toggle for desktop |
| Feedback | Sound plus a small popup |
| Editing | Trim and per-track volume |
| Sharing | Discord |
| Storage | `D:\Clips` (`Videos\Clips` if D: is missing or under 100 GB, which is usually a recovery partition), one folder per game, never auto-deleted |
| App style | Tray app with a library window that opens on demand |
| If a game blocks capture | Switch to monitor capture and tell you |
| Foundation | Our own lightweight engine |
| Visual style | Lumen, your design system, for every interface |
| Who codes | Claude writes, you test |

### Not in version 1

Automatic recording of whole sessions, screenshots, region capture, automatic highlights, montage editing, share links, in-game overlay, webcam, direct VR headset capture, and HDR output.

## 2. Your hardware, and what it means

| Part | What you have | Effect on the design |
|---|---|---|
| GPU | RTX 3070 | Has a dedicated video encoder (NVENC) separate from the part that draws games. Supports H.264 and HEVC encoding, not AV1. |
| CPU | i5-13600KF, 14 cores | Plenty spare. No integrated graphics, so all video work goes through the 3070. |
| RAM | 32 GB | A 30-second buffer needs about 115 MB, so it can live entirely in RAM. |
| Main monitor | 2560x1080, 200 Hz | We must sample 60 fps out of 200 without doing 200 frames' worth of work. |
| Second monitor | 1920x1080 | Available as a whole-monitor target. |
| Drives | NVMe (C:, 278 GB free), hard drive (D:, 1,147 GB free) | D: is fast enough, since it only receives finished clips. |
| Audio | SteelSeries Sonar, Voicemod | Both re-route sound through virtual devices, which can cause echo in clips. See section 6. |

## 3. Performance budget

The results come from our test game on your PC, not from real games.

| Measure | Target | Result |
|---|---|---|
| Average FPS loss while buffering | 3% or less | **4.9% with the GPU maxed out: misses the target.** 0.0% with the game capped at 120 fps. |
| 1% low FPS loss (stutter) | 5% or less | **5.9% with the GPU maxed out: misses the target.** 0.9% capped. |
| CPU while buffering | Under 2% | About 0.2% |
| RAM while buffering 30 s | Under 350 MB | 297 MB in the test game, whose picture compresses unusually well. **At the full 30 Mbps, expect about 370 MB, slightly over the target.** A 120-second buffer measured 428 MB, and could reach about 730 MB. Both higher figures are estimates. |
| RAM with no game running | Under 30 MB, with CPU at about 0% | 11 MB, with no measurable CPU |
| Disk writes while buffering | None | None by design, apart from a small log |
| Hotkey to confirmation sound | Under 0.2 s | Not measured |
| Hotkey to finished file | Under 2 s (longer if D: has to spin up) | 0.4 s for a 10-second clip on C: |

**How we measure:** `tests/fps_cost.py` switches the recorder on and off during one long run of the test game, and compares each "on" stretch with the "off" stretches around it.

**What the miss means:** most of the cost is Windows' own capture, which took about 4.4 to 5.6% by itself in testing, so tuning our code can't remove it. The other Windows capture method cost 12 to 13%. **Capping a game's FPS slightly below what your GPU can reach avoids the loss.**

## 4. Architecture

Three separate programs, each running only when needed:

```text
 AGENT (always on, tiny)          RECORDER (only while capturing)
 tray icon, hotkey, sound,  --->  screen + audio -> GPU encoder
 popup, game detection,           -> RAM buffer -> clip file
 restarts a crashed recorder             |
        |                                v
        +--- opens on demand --->  LIBRARY (only while open)
                                   browse, trim, mix, export
```

This split serves both main goals:

- **Performance:** with no game running, no video code is loaded. Closing the library frees all of its memory.
- **Reliability:** a graphics driver crash can take down the recorder, but the agent survives, restarts it and tells you. The footage in the buffer at that moment is lost.

### Technology choices

| Part | Choice | Why |
|---|---|---|
| Agent and recorder | C++20 | The Windows capture, audio and GPU interfaces are built for it. No garbage-collection pauses. |
| Screen capture | Windows Graphics Capture | Built into Windows and doesn't touch the game process. |
| Encoding and file writing | FFmpeg libraries, LGPL build | One interface covers NVIDIA now and AMD and Intel later. Also writes MP4 and encodes AAC audio. |
| Audio capture | WASAPI process loopback | The Windows feature that records one app's sound separately. |
| Library window | C# with WPF on .NET Framework 4.8 | Comes with Windows 11, so friends have nothing extra to install. This replaced the original choice, .NET 10. |
| Clip playback | The mpv player, run inside our window | Hardware-accelerated, and can mix several audio tracks live. |
| Library index | None: the clips folder is scanned each time | Opens in about 0.3 s, and there is no database to get out of step. Replaced the planned SQLite. |

**Why not build on OBS's engine?** It would be quicker to start, but it is a full streaming toolkit, it's GPL-licensed, and its best-known capture method hooks into the game, which is what anti-cheat dislikes.

**Minimum Windows version:** Windows 11. Per-app audio capture is documented from build 20348, which rules out ordinary Windows 10.

## 5. Video pipeline

1. **Capture.** Windows hands us each frame as a texture already on the GPU. We ask for at most one every 12 ms (about 83 per second), because asking for exactly 60 skipped frames on your 200 Hz monitor. Frames are handled six at a time, so the GPU is interrupted 10 times a second instead of 60. Games slower than about 75 fps are shown in order, and for faster ones we pick the frame nearest each 1/60 s. Audio uses the same clock, so it stays matched. Where Windows doesn't support that limit, we drop the extras before doing any work on them.
2. **Convert.** The GPU converts the frame to the encoder's color format.
3. **Encode.** NVENC compresses it. Raw frames never pass through system RAM.
4. **Buffer.** Compressed video goes into a fixed-size ring in RAM, and the oldest second drops off as a new one arrives.
5. **Save.** The hotkey marks the last 30 seconds and a background thread writes them out. Buffering never pauses, so you can clip again immediately.

| Setting | Default | Reason |
|---|---|---|
| Codec | H.264 | Plays inline in Discord. User reports say HEVC often doesn't. |
| Resolution | Same as the game, up to 2560x1080 on your monitor | Your choice |
| Frame rate | Constant 60 | Editors and Discord handle it best |
| Bitrate | About 30 Mbps, variable | 30 seconds is about 115 MB. Tuned by eye in milestone 1. |
| Keyframe | Every 1 second | Allows fast trimming with no quality loss |
| Clip length | 10 to 120 seconds | 120 seconds needs about 450 MB of RAM |

### Optimizations built in from the start

| Optimization | What it avoids |
|---|---|
| Handle frames six at a time | Interrupting the game's GPU work 60 times a second |
| Frames stay on the GPU from capture to encode | Copying gigabytes per second through RAM |
| Limit the frame rate at the source (12 ms between frames) | Receiving every frame the game draws |
| Buffer compressed video, not raw | Tens of GB of RAM |
| Buffer in RAM, not on disk | Constant SSD wear and disk stutter |
| All buffers allocated once at start | Memory hiccups mid-game |
| Encoder extras such as look-ahead off | Features that can use the same GPU parts as the game |
| React to Windows events instead of polling | Background CPU use |
| Never block on the hard drive | Stutter while D: spins up |
| Never wait for the GPU to finish | Stalls of up to 93 ms, seen in testing |
| No decorative rendering in the tray or popup | GPU work during games |

## 6. Audio pipeline

Each clip contains five audio tracks:

| Track | Contents |
|---|---|
| 1 | **Full mix** of everything below |
| 2 | Game |
| 3 | Microphone |
| 4 | Voice chat (Discord) |
| 5 | Everything else (music, browser) |

**Why a full mix?** Most players play only one audio track, normally the first. Without the mix, a clip dropped straight into Discord would probably have only game sound. The extra tracks add only about 3% to the file size.

Problems this design handles:

- **"Everything else" isn't one switch.** Windows can include or exclude one app per capture, not "all except the game and Discord". So we capture each sound-making app separately and sort them into tracks.
- **Sonar and Voicemod.** In testing, Sonar did not echo app sound, but its own process carries an exact copy of the Sonar microphone. Recording it would put your voice in "Everything else" too, so `SteelSeriesSonar.exe` and other mixers go on an ignore list. Voicemod wasn't running and is still untested.
- **Quiet games.** App sound is recorded before Sonar adjusts it, so a clip may not match what you hear. In Minecraft, the game peaked at -31 dB and your voice at -15 dB. The full mix therefore has a volume setting for each track, and you can rebalance any clip later.
- **Surround outputs.** Sonar's Gaming output has 8 channels, and Windows makes sound 10.5 dB too quiet when it folds that to stereo. We record all the channels and fold them ourselves, and the level is now correct on all 8 of your outputs. This probably explains part of the quiet Minecraft recording, but that needs a new test.
- **Programs that launch games.** Windows counts everything a program started as part of it. Opera launched Roblox, so Opera's sound included an exact copy of the game. In that case we record only the browser's own sound process, so its music stays in the clip and the game isn't doubled.
- **Drift.** Audio devices run on slightly different clocks than the video. Everything is stamped from one clock and gently resampled to stay in sync.

**Choosing the mic.** The app never just trusts the Windows default. In the first Minecraft test, closing SteelSeries GG also closed Sonar, and Windows switched to a headset mic that was silent. So:

- You pick your mic in settings, with a live level meter to prove it works.
- You also pick a second mic, used if the first disappears. Yours is set to Sonar's mic, then "USB Audio CODEC".
- If the mic sends complete silence for 10 minutes, the tray icon turns yellow. Shorter silences are normal, because noise gates mute the mic when nobody talks.

Our confirmation sound is never captured, because our own app is left out of the list.

## 7. Detecting games

The agent is told by Windows whenever the active window changes, and then checks in this order:

1. **Your own rules:** apps you've marked as "always" or "never".
2. **Known games:** installed Steam and Epic games, plus built-in entries for Roblox, Minecraft Java (`javaw.exe` or `java.exe`, checked by window so that other Java programs don't count) and Minecraft Bedrock.
3. **Best guess:** an unknown fullscreen app. It isn't recorded, but a popup says so once and the tray menu offers to record it from then on.

**Switching rules:**

- The game keeps being captured when you Alt+Tab, and only the game appears in the clip.
- After a game closes, its buffer stays for 60 seconds so you can still save the ending.
  If another game opens inside that minute, the old recorder keeps its buffer to the end of the minute and the tray menu shows "Save the ending of <game>" (a LAST GAME row). It never saves a clip by itself. (19 December; the owner's log showed Roblox reopening 20 to 50 seconds after closing four times in one night.)
- If you manually pick a monitor or window, that choice wins until you turn it off.

### Anti-cheat rules

The app will never inject code into a game, hook its graphics, read its memory, install a driver, or draw inside it. It asks Windows only for the process name. This is the lowest-risk approach available, but no one outside the anti-cheat companies can guarantee how a given game will react.

Exclusive fullscreen worked with our test program on your PC, but individual games may differ. If one fails, the fix is to set it to borderless or windowed fullscreen, and the app will say so.

## 8. Reliability

### The tray icon always tells the truth

| State | Meaning |
|---|---|
| Gray (`text-subtle`) | Idle, no game running |
| Green (`success`) | Buffering, and real frames and audio have arrived in the last few seconds |
| Yellow (`warning`) | Working with a problem, such as a missing mic or monitor fallback |
| Red (`danger`) | Not recording, with the reason |

Green depends on data actually arriving, not on the recorder merely being switched on.

### What happens when things go wrong

| Problem | Response |
|---|---|
| Game window is black (judged by average brightness, since one overlay popup fools a peak check) | Compare it with the monitor. If the monitor shows a picture, switch to it and notify you. If both are black, treat it as a loading screen and keep checking. |
| Monitor is blocked too | Go red and explain. Some apps block all capture. |
| Alt+Tab during monitor fallback | Freeze the picture until the game is back, so private windows stay out of the clip |
| Recorder crashes or the GPU driver resets | Restart automatically and notify you |
| Windows changes the default audio device | Keep using the chosen mic, and keep following each app's sound to its new device |
| A virtual mic's clock overflows (Sonar's does after the PC has been on for 51.2 hours) | Work out the right time, so the mic track isn't lost |
| Headset or mic unplugged | Keep recording with silence on that track, and reconnect when it returns |
| Resolution changes | Restart the encoder at the new size once a new picture arrives, and keep repeating the old one until then. A clip can't reach back past the change. |
| Nothing has been seen yet, such as a game that starts minimized | Go red with "No picture" after 5 seconds, and clear it when the picture appears |
| Settings change while recording | Apply volumes, mic, apps, clip length and folder without restarting, so the replay is kept |
| The hotkey is taken by another app | Say so, and keep trying quietly until it's free |
| PC sleeps and wakes | Restart the recorder 3 seconds after waking |
| D: is missing or full | Save to the Videos folder and notify you |
| Power loss during a save | Clips are written under a temporary name and renamed when complete, so a half-written file never looks finished |

### Feedback after the hotkey

- **Immediately:** a short sound confirms the keypress was accepted.
- **When the file is finished:** a small popup such as "Saved 30 s, Roblox". It's hidden from screen capture and never takes focus from the game. Clicking it opens the clip list in the library.
- **On failure:** a different sound, plus the reason.

The default hotkey is `Alt+F8`, changeable in settings. If another app already uses it, you're told at startup.

### Long recordings (added 23 December 2026)

`Alt+F7`, or Start recording in the tray menu, starts one; the same stops it. It writes the video the replay already makes to the drive as you play, so the game pays almost nothing extra: 0.2% average FPS with the graphics card maxed out and 0.0% capped at 120 fps, on top of the replay's own cost, recording to the hard drive. Saving clips keeps working.

- The file is complete after every second, so a crash loses the last moment only. The next start gives it its normal name.
- It stops by itself, and says why, when the game closes, the drive is down to 10 GB, or the drive can't keep up.
- It carries on in a new file when the picture changes size, the recorder restarts or the PC wakes from sleep.
- While one runs, Clipper stays with that game even if another comes to the front.
- The key is `Alt+F7` because another app on your PC already holds `Alt+F8`, `F9` and `F10`.

The full reasoning is in `docs/superpowers/specs/2026-12-23-long-recordings-design.md`.

## 9. Library, editing and sharing

The layout follows SteelSeries Moments, drawn with Lumen's colors and controls.

**Library:** a status bar on top (what's being recorded, clip length, hotkey), then clip cards grouped by day, with search, a filter by game or favorites, and sorting. Search looks at the name, game and date, and every word has to match. Files are stored as:

```text
D:\Clips\Roblox\Roblox 2026-12-13 21-04-33.mp4
```

You can move, rename or delete clips in File Explorer and the library will catch up. For friends without a D: drive, the default is `Videos\Clips`.

**Editor:** the video takes the full width, with a timeline underneath that has one row for the picture and one per sound track, each with its waveform. Editing never changes the original file:

- **Trim:** drag the start and end handles. The cut is always exact. The picture is only re-encoded when the start isn't on a frame that can be cut without it.
- **Audio:** each track's speaker button opens its volume and mute, heard live. Changing only the sound leaves the picture untouched.
- **Crop** (added 16 December 2026): the Crop button or `C` shows a still frame of the current moment with a box. Drag its corners or sides to resize it, its middle to move it, or outside it to draw a new one; any shape works, from vertical to square. Moving in the timeline updates the frame. `Enter` or Done keeps it, `Esc` puts back the crop from before, Reset keeps the whole picture. Afterwards the video plays cropped, and every save and Discord copy is cut to the box, which means re-encoding the picture. A still frame stands in while cropping because Windows can't draw the box on top of the video. Each clip opens uncropped.
- **Shape** (added 24 December 2026): a list next to Crop fits what's kept into a phone (9:16, 1080 × 1920) or square (1:1, 1080 × 1080) video with black bars, for TikTok, Shorts and Reels. Nothing is cut off; cropping the sides first makes the game bigger. The player shows the same shape, and saves, Discord copies and library pictures follow it, which means re-encoding the picture. Black rather than a blurred copy of the game: the owner asked for black.
- **Edits are remembered** (added 16 December 2026): trim, crop, shape and sound are kept for each clip as you change them, so it reopens, shows its length and picture in the library, and is sent by `Alt+D` the way you left it. The video file itself stays complete; "Undo edits" goes back to the clip as recorded. They are kept in `edits.json` beside `settings.ini`.
- **Clip list:** a button or `Ctrl+F` slides in a searchable list beside the video, so you can switch clips without leaving the editor. `Enter` opens the first match and `Esc` hides the list. The video moves over because Windows can't draw the list on top of it.

**Copy for Discord:** one button that applies the edits, mixes the audio into one track, checks the size, and puts the file on the clipboard ready to paste.

| Discord plan | Limit | What happens to a 30 s clip (about 115 MB) |
|---|---|---|
| Nitro (you) | 1 GB | Sent at full quality, no video re-encoding |
| Nitro Basic | 50 MB | Re-encoded to about 12 Mbps, still good |
| Free | 20 MB | Re-encoded to about 5 Mbps at a lower resolution |

Discord has changed these limits twice since August 2026, so they are editable settings, not fixed values.

**Send to a channel:** a clip can be posted straight to one Discord channel through a webhook, a private link made in the channel's settings. No bot has to run.

- For 10 seconds after a clip is saved, a second hotkey (`Alt+D`) sends it. The rest of the time other apps keep that key. The editor has a "Send to channel" button for trimmed clips.
- Nothing is sent unless you choose that clip. The mic and voice chat can be left out of clips sent with the hotkey.
- The size limit comes from the server's boost level, assuming webhooks follow it: 20 MB at level 0 or 1, 50 MB at 2, 100 MB at 3. At 20 MB, your 30 s Roblox clip came out at 720p, and took 26 seconds to shrink and send in a test against a stand-in for Discord.
- Uploads started with the hotkey are held to about 1 MB a second so the game keeps its connection. The effect on FPS hasn't been measured.
- The link is encrypted for your Windows account in `discord.key` and never written to `settings.ini` or the logs.

**Storage:** nothing is ever deleted automatically. The app warns you when free space drops below 50 GB. At about 115 MB per clip, your current free space holds roughly 9,000 clips.

### Look and feel: Lumen

Every interface uses the Lumen design system: the library, settings, tray menu and popup. A copy of its rules and values is in `design/lumen/`, and colors, spacing and type are generated from `tokens.json` rather than typed in by hand.

| Screen | How Lumen applies |
|---|---|
| Library window | `bg` behind, clips as `surface-2` cards, `space-8` page margins |
| Clip editor | Timeline and clip list on `surface-1`. Each track has its own color: game blue, microphone amber, voice chat purple, everything else green. Volume uses the Lumen slider. |
| Copy for Discord | The one primary (accent) button in the editor |
| Game filter and sorting | Drop-down lists |
| Tray menu and popup | Taskbar flyout: 360 px wide, `surface-1`, 8 px above the taskbar or in a screen corner. The menu (redesigned 17 December 2026, option A of an audition): status, one Save button with the hotkey as a key cap, what to record as three side-by-side choices (Games, Monitor, Window) whose list opens in place, and Library, Folder, Settings and Quit as icons along the bottom. `agent.exe --menu-preview <folder>` draws its states to pictures without showing anything. |
| Status | Always a colored dot plus a word, such as "Buffering" |

Four adjustments for this app:

- **Fonts come from a folder.** Lumen loads Montserrat from Google Fonts, but this app makes no network requests. It uses Montserrat's `.ttf` files if they're in a `fonts` folder next to the app, and Segoe UI otherwise. The font files still need to be added.
- **The popup appears without animation while a game runs.** Lumen's flyout fade stays everywhere else.
- **The light-controller colors aren't used.**
- **Sound tracks have their own colors.** Lumen has no set for telling categories apart, so four were added in `Theme.xaml`, used only on the timeline. Every track is still labeled by name.

## 10. Privacy and friends

- No account and no telemetry. Clips leave the PC only when you share them, or when you choose to send one to your Discord channel.
- **Updates (added 18 December 2026):** an installed copy asks GitHub once a day (and a minute after it starts) whether the project has a newer release. That request shows GitHub the PC's IP address, like visiting any website, and sends nothing else. A new version shows as "Update to …" in the tray menu, with one popup, and installs only when clicked, never while a game is open or its last minute is held, never while a monitor or window picked by hand is recorded (added 22 December 2026), and never during a Discord send: it waits until those are over. The download must come from GitHub, match the checksum GitHub lists for it, and be signed with your update key (added 19 December 2026). What is signed is the version and the file together, so an old signed setup can't be uploaded under a newer tag to roll friends back. That key never leaves your PC, so someone who took over the GitHub project still couldn't push an update to friends. A failed update puts the old programs back and starts Clipper again. A portable copy (your own, in `C:\Dev\Clipper`) never checks; it is updated with `package.ps1`.
- Voice chat is recorded, so let people on the call know.
- **Installer (built 18 December 2026):** `Clipper-Setup.exe`, one file. It installs for the current user only, without admin rights, into `%LOCALAPPDATA%\Programs\Clipper`, adds a Start menu entry, turns on Start with Windows, lists Clipper in Installed apps (with an uninstaller that keeps clips and settings) and starts it. Settings live in `%LOCALAPPDATA%\Clipper`, apart from the programs, so updates never touch them. It isn't code-signed, so Windows shows a "protected your PC" warning once.
- **GPU support:** version 1 is tested on NVIDIA only. Recording and exporting fall back to AMD's encoder or the one built into Windows. **Recording with the Windows encoder failed in a test on your PC**, because it doesn't accept frames straight from the GPU. It needs frames copied to memory first, which isn't built yet. Exporting passed its tests with the Windows encoder on your PC, but nothing has run on an AMD or Intel graphics card. **Laptops with two graphics chips (19 December):** if no encoder opens on the chip Windows picks (often the Intel one), the recorder now tries the others, NVIDIA and AMD first. Played back on this PC with a software device standing in for the wrong chip (`CLIPPER_TEST_FIRST_SOFTWARE`, in `tests/window_cases.py`); not seen on a real laptop. **Intel-only PCs still can't record:** there is no Intel (QuickSync) or software encoder yet. The tray says so in plain words, and FFmpeg's own reason is in recorder.log.
- **Licenses (18 December 2026):** every copy carries a `licenses` folder: `NOTICES.txt` (what is included, which version, under which license, where its source is) and the GPL 2, GPL 3 and LGPL 3 texts. Settings → About opens the notices. FFmpeg is the LGPL build, used as separate DLLs. **mpv is GPL:** the official Windows build is configured with its GPL parts on. It runs as its own program, so Clipper's own code isn't affected. The notices point to mpv's and FFmpeg's source at the exact versions on GitHub; Clipper doesn't host copies of that source itself. The libraries built into FFmpeg (dav1d, Opus and others) are named but their individual license texts aren't included, because the FFmpeg build doesn't provide them.

## 11. Build plan

Each milestone ends with something you can test. The riskiest parts come first.

### Milestone 0: Prove the risky parts
Small throwaway test programs in `spikes/`, no interface. Build output goes to `C:\Dev\build`.
- [x] Install the tools: Visual Studio C++ Build Tools, the FFmpeg libraries and the mpv player. The .NET 10 SDK can wait until milestone 4.
- [x] Capture a test program in windowed, borderless and exclusive fullscreen
- [x] Minecraft video
- [x] Minecraft sound and your mic, on separate tracks (needs Sonar open)
- [x] Roblox: picture correct at 2560x1080, 0 repeated frames out of 899 (early test tool)
- [ ] Phasmophobia and Fortnite
- [x] Record several apps and the mic separately, with Sonar running
- [x] Discord with a music bot is recorded separately from Minecraft, Roblox and your mic
- [x] Remove the yellow border Windows draws around captured windows
- [x] Play a clip with several audio tracks at adjustable volumes

**Done when:** every item works, or we've changed this document to suit.

#### Results so far (13 December 2026)

| Question | Result |
|---|---|
| Is the picture captured correctly? | Yes, in windowed, borderless and exclusive fullscreen |
| Can the yellow border be removed? | Yes, Windows allows it without packaging the app |
| Smooth 60 fps? | Yes with a capped game: 0 to 7 repeated frames out of 720 |
| CPU use | 0.1 to 0.4% |
| FPS cost, game capped at 120 | None on average (119.5 with and without). 1% lows were too noisy to judge. |
| **FPS cost, GPU maxed out** | **About 5% against the typical run, 7.5% averaged over the first three pairs. Misses the 3% target.** |
| **Smoothness, GPU maxed out** | **15 to 107 repeated frames out of 720. Not good enough.** |
| Minecraft 26.4, 127 mods | Picture correct at 2560x1080. 133 of 899 frames were repeats, because the menu runs at 60 fps. |
| Fix for 60 fps stutter (short queue) | Test game at 59 fps: different pictures rose from 523-546 to 594-595 out of 598 |
| Minecraft in a world, GPU at 98% | Picture and sound correct. 72 of 899 frames were repeats, about 65 of them during motion. Part of that may be a stall in the test tool itself (up to 93 ms), since removed. |
| Separate audio per app | Works with Minecraft and your mic: no trace of one in the other |
| Adjustable tracks and lossless trim | Works. A 10-second edit saved in 0.25 s. |
| 30-second clip size | 116 MB, as planned |

The FPS numbers are rough: runs without the recorder varied from 106 to 122 fps, and other clipping tools and a Java program were running.

### Milestone 1: Video replay (built)
- [x] Find what costs FPS when the GPU is maxed out. See section 3.
- [x] GPU capture, encoding, RAM buffer and hotkey save
- [x] Automated FPS comparison
- [ ] Meet the 3% target with the GPU maxed out. Windows' own capture costs more than that, so this stays a known limit.

### Milestone 2: Audio (built)
- [x] All five tracks, in sync
- [x] 40-minute test: sound stayed 10 to 44 ms behind the picture, with no repeated frames and steady memory use
- [ ] A 2-hour session, which was the original goal
- [ ] Finished app: a live Discord call with other people talking, and Voicemod

### Milestone 3: Daily use (built)
- [x] Tray app, game detection, hotkey, sound, popup and settings
- [x] Monitor and window targets. Saving a clip from a chosen window was tested with the recorder, not through the menu.
- [x] Simulated failures: recorder crash and freeze, blocked window, missing drive, resized window, hung game, switching games
- [ ] Failures that need you or real hardware: unplugged mic, full drive, sleep and wake, graphics driver reset
- [ ] Use it for a week

**Done when:** every hotkey press during that week gives you either a good clip or a clear reason why not.

### Milestone 4: Library (built)
- [x] Browse, search, favorites, trim, mix, rename, delete and Copy for Discord, tested with real mouse and keyboard input
- [ ] Paste a clip into Discord

### Milestone 5: Friends
- [ ] Choose a name
- [x] Installer and updates from GitHub releases (18 December)
- [x] License notices (18 December)
- [ ] First-run setup
- [ ] Testing on at least two other PCs, ideally one with AMD or Intel graphics

**Done when:** a friend installs it and saves a clip without your help.

### Test games

| Type | Suggested games | What it tests |
|---|---|---|
| Anti-cheat | Fortnite | Capture is allowed, with no warnings |
| Unusual windows | Roblox, Minecraft | Detection |
| Steam | Phasmophobia | Detection, and performance in a real 3D game |

## 12. Biggest risks

| Risk | Likelihood | Plan |
|---|---|---|
| Frames drop when a game maxes out the GPU | Fixed in the test game (0% repeats) | Confirm in modded Minecraft |
| Recording costs about 5% FPS when the GPU is maxed out | **Confirmed** | Cap the game's FPS, which brought the loss to zero in testing |
| A game can't be captured in exclusive fullscreen | Medium | Monitor fallback, plus advice to use borderless |
| Sonar or Voicemod duplicates sound | Low | Sonar tested. Ignore list for audio mixers. |
| Hotkey doesn't work in games run as admin | Low to medium | Not tested yet |

## 13. Still to decide

1. **Name.** The app needs one before milestone 5.

Decided on 13 December 2026:

- **Project location:** build files go to `C:\Dev\build`, outside the source folder. (Since 16 December 2026 the source lives in the Ethical-Projects GitHub repo, in `Clipper/`.)
- **Test games:** Minecraft, Roblox, Phasmophobia and Fortnite.
- **Accent color:** Lumen's `#204454`, unchanged. Because it's close to the dark surfaces, on/off and slider positions must also be clear from the thumb and a text value.

## Sources

- Discord limits: [File Attachments FAQ](https://support.discord.com/hc/en-us/articles/25444343291031-File-Attachments-FAQ), [October 22, 2026 update](https://discord.com/blog/discord-update-october-22-2026)
- HEVC in Discord (user reports): [feature request](https://support.discord.com/hc/da/community/posts/360051091674-Support-Video-Playback-for-HEVC-H-265-Videos)
- Capture border: [IsBorderRequired](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.isborderrequired)
- Capture rate limit (exists, barely documented): [MinUpdateInterval](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.minupdateinterval)
- Per-app audio: [process loopback parameters](https://learn.microsoft.com/en-us/windows/win32/api/audioclientactivationparams/ns-audioclientactivationparams-audioclient_process_loopback_params)
- Hiding the popup from capture: [SetWindowDisplayAffinity](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowdisplayaffinity)
- Valorant and capture methods (user reports): [OBS forum](https://obsproject.com/forum/threads/obs-not-capturing-valorant-unless-its-in-windowed-fullscreen.182548/)
- GPU overload and admin mode: [OBS troubleshooting](https://obsproject.com/kb/encoding-performance-troubleshooting)
- NVENC accepting GPU textures: [FFmpeg source](https://ffmpeg.org/doxygen/trunk/nvenc_8c_source.html)
- Licensing: [FFmpeg legal page](https://www.ffmpeg.org/legal.html), [mpv](https://github.com/mpv-player/mpv)
