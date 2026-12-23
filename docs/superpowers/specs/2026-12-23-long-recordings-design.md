# Long recordings

**Why:** the replay only holds the last moments. The owner also wants to record longer videos.
**Decided by the owner (23 December 2026):** they start and stop a recording themselves. Everything else below was
proposed to them and not objected to, except where marked *my call*.

## What it does

- **Start recording** in the tray menu, under Save, and a hotkey. The same button and key stop it.
  The key is **Alt+F7** (*my call*: the owner was told Alt+F9, but another app on their PC already holds F8, F9 and F10).
- A sound and a popup when it really starts and when it is saved. The menu shows the running time.
- The replay keeps working; saving clips during a recording is unaffected.
- It records what Clipper is already watching. Nothing being watched: it says so.
- It ends by itself, and says why, when the game closes, the drive is down to 10 GB, or the drive fails or can't keep up.
- The file is `<Game>\<Game> recording <date> <time>.mp4`, so the library lists it. Cards say "Recording".

Not included: pausing, automatic recording of every game, separate quality settings, splitting by size.

## Approaches

1. **Write the packets the replay already makes to disk (chosen).** No second encoder, so almost no cost to the game.
   The picture can't change size inside one file.
2. A second encoder for the recording. Its own quality, but it costs the game FPS, which goal 1 forbids.
3. Keep raising the replay length. Hours don't fit in memory, and a crash loses everything.

## How

- `src/recorder/recording.*` in the `clips` library: a queue fed by `ReplayBuffer`, and one low-priority thread that
  writes. Nothing touches the disk on the video thread. The queue is capped (512 MB); past that the drive is too slow.
- It starts at the last keyframe already held, so nothing after the key press is missed.
- FFmpeg's `hybrid_fragmented` MP4: complete after every second, and turned into an ordinary MP4 at the end without
  copying. Checked with a killed process: plays and seeks.
- While being written it is `<name>.mp4.recording`. `.partial` can't be used, because leftovers of that name are deleted.
  Leftovers of `.recording` are renamed to `.mp4` by the next recorder or library. Windows refuses to rename one that is
  still being written, so a live one is safe.

| What happens | The recording |
|---|---|
| Stop, or another monitor, window or game picked in the menu | saved |
| Game closes | saved at once |
| A second game comes to the front | carries on with the first; Clipper doesn't switch games during a recording (*my call*) |
| Picture changes size, or falls back to the whole monitor | carries on in a new file |
| Same game opens a bigger window, recorder restarts, PC wakes from sleep | carries on in a new file |
| Clipper or the PC crashes | what was written is kept and appears in the library |

- Lines between programs: `record start`, `record stop` in; `recording path`, `recorded path seconds why [elsewhere]`,
  `record-failed why` out. `why`: `stopped`, `closed`, `full`, `slow`, `size`, `interrupted`, `quit`, or `error …`.
- The `ClipperAgent` window title keeps its words: Taskbar Widgets reads them.
- **Library with hour-long files:** waveforms are read as a stream instead of held in memory, keyframes come from the
  file's index instead of reading the whole file, lengths show hours.

## Done when

Unit tests for the writer; `tests/recording.py` against the real recorder and a test tray app (start, stop, clips
meanwhile, size change, game closing, kill, full drive); a file over 4 GB opens; opening an hour-long recording is
timed; the FPS cost is measured.

Later the same day the owner said they won't record for as long as an hour, so nothing more is tuned for that length.
