# Tape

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
| Ctrl+← → | Previous or next cut |
| I O | Selection starts or ends here |
| Esc | Clear the selection |
| X, Delete | Cut the selection |
| T | Keep only the selection |
| S | Silence the selection |
| + − | 1 dB louder or quieter (the selection, or everything) |
| Ctrl+Z, Ctrl+Shift+Z | Undo, redo |
| Ctrl+E | Export (WAV, FLAC, MP3, Opus, M4A) |
| Ctrl+O | Open a recording |
| Ctrl++ Ctrl+−, scroll | Zoom in or out |
| ? | Show or hide the shortcuts |
| Q | Quit (asks first if there are unexported edits) |

The mouse works too: click to move the playhead, drag to select.

## Commands

```
tape info <file> [--json]
tape export <file> --edits <edits.json> -o <out> [--json]
```

`edits.json` lists the stretches to keep, in seconds:
`{"version":1,"stretches":[{"start":0,"end":4,"gain_db":0,"mute":false}]}`.

## Build and test

```
bin/build
bin/test
```

The design is in [docs/design.md](docs/design.md).
