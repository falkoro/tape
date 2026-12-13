# Tape

![Tape with four pauses marked and a stretch of speech selected](docs/screenshot.png)

A keyboard-first audio editor for voice recordings on Omarchy. Open a recording (or a
video's sound), cut what you don't want, and export a copy next to the original. The
original is never changed and nothing is ever overwritten.

Needs ffmpeg (`omarchy-pkg-add ffmpeg`).

## Keys

| Key | Does |
| --- | --- |
| Space | Play or pause (the selection, if any) |
| J K L | Back, stop, forward; again to go further |
| ← → | Move 1 second |
| Alt+← → | Move 0.1 second |
| Shift+← → | Select while moving |
| Ctrl+← → | Previous or next cut or marked pause |
| I O | Selection starts or ends here |
| Esc | Clear the selection |
| X, Delete | Cut the selection |
| T | Keep only the selection |
| S | Silence the selection |
| + − | 1 dB louder or quieter (the selection, or everything) |
| F | Fade the selection: in if it starts in the first half of the recording, out if in the second |
| C | Clean voice on or off: noise reduction, a low cut at 80 Hz and even loudness. The raw sound plays until the cleaned copy is ready, then playback switches at the same moment |
| P | Mark pauses over 1.0 s; P again shortens each to 0.5 s, as one undo step |
| Shift+P | Change those two lengths |
| R | Record from the default microphone; R again stops, keeps the WAV in ~/Music/Tape and opens it |
| Ctrl+Z, Ctrl+Shift+Z | Undo, redo |
| Ctrl+E | Export (WAV, FLAC, MP3, Opus, M4A) |
| Ctrl+O | Open a recording |
| Ctrl++ Ctrl+−, scroll | Zoom in or out |
| ? | Show or hide the shortcuts |
| Q | Quit (asks first if there are unexported edits) |

The mouse works too: click to move the playhead, drag to select.

Edits are saved as you go, in Tape's cache next to the decoded copy. Opening the same
file again offers to continue where you left off. The cache keeps the last 5 files.
Export with clean voice on measures the edited result and brings it to -16 LUFS,
true peak at most -1.5 dBTP (two-pass loudnorm).

## Commands

```
tape info <file> [--json]
tape export <file> --edits <edits.json> -o <out> [--json]
tape clean <file> -o <out> [--loudness -16] [--json]
tape pauses <file> [--longer-than 1.0] [--json]
```

`edits.json` lists the stretches to keep, in seconds:
`{"version":1,"stretches":[{"start":0,"end":4,"gain_db":0,"mute":false}]}`. A stretch
may also carry `"fade_from"` and `"fade_to"` (0 to 1), and `"clean": true` cleans the export.

`TAPE_RECORD_INPUT` replaces the recording's ffmpeg input options (default
`-f pulse -i default`); the tests record a generated source with it.

## Languages

Tape follows the language picked in Omarchy, live. Besides English it has catalogs for
Omarchy's 49 other languages, machine-translated through the sync script Folio uses
(`scripts/i18n-sync.py`, taken from Folio): they are not yet reviewed by native
speakers. A string missing from a catalog shows in English. `python3
scripts/i18n-sync.py pending` lists what each language still lacks, and `translate
--locale <code>` fills one with Muse.

## Build and test

```
bin/build
bin/test
```

The design is in [docs/design.md](docs/design.md).
