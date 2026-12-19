# Ponder log

One line per area: when it was last looked at, how, and what is open.

| Area | Last reviewed | How | Open |
|---|---|---|---|
| `src/agent` (tray app, menu, games, updates logic) | 2026-12-19 | Full read by reviewer and me; ending, settings, update flow fixed and tested | Silent audio failure, stale "Record X as a game" row, `agent --quit` by class, `playing()` scope |
| `src/recorder` | 2026-12-19 | Full read; soak 25 min, 120 s buffer memory, forced encoders, forced software adapter | Intel-only PCs, black windowed games, startup cleanup on a slow drive |
| `src/common` | 2026-12-19 | Full read; settings edit and round-trip tests | None |
| `src/library` | 2026-12-19 | Full read; LibraryUi 40+ checks | Edits keyed by path, unbounded log, Recycle Bin wording |
| `src/setup`, `signing-key.ps1`, `package.ps1` | 2026-12-19 | Full read; updates.py (installs, updates, rolls back, uninstalls) | Real release must be rebuilt for 1.0.0; no uninstall entry after a late install failure |
| `tests/` | 2026-12-19 | Reviewed for vacuous checks, flakiness and reach into the owner's PC | Timing-dependent tests; always-0 exit codes; `sync.py` has no pass/fail |
| `spikes/`, `Theme.xaml`, `Window.xaml`, `cmake_lumen.cmake` | not read in full | Skimmed | Read them next run |
