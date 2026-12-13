# Tape design

Tape is a keyboard-first audio editor for voice recordings on Omarchy: podcasts,
voice-overs, meetings and voice memos. Open a recording, clean up the sound, cut
mistakes and long pauses, and export a copy. It is one window, one binary, and it
follows the Omarchy theme and language live.

Written from scratch; no code from other audio editors.

## Principles

- **The original is never changed.** Tape only reads the source file. Exports go to a
  new file next to it, `<name> (edited).<ext>`, then `(edited 2)` and so on; an
  existing file is never overwritten.
- **Offline.** Tape makes no network calls.
- **Instant editing.** A cut, fade or volume change is heard at once while playing.
  Opening a file never blocks the window.
- **Only Omarchy's own dependencies:** Qt 6 (base, declarative, multimedia, SVG,
  Wayland) and the `ffmpeg` and `ffprobe` tools, run through `QProcess`. Tape does not
  link libav.
- **Says what's wrong.** If ffmpeg or a microphone is missing, the window says so
  plainly instead of quietly doing less.

Out of scope for now: multiple tracks, effect plugins, spectrograms, pitch and tempo
tools, and putting edited audio back into a video.

## How it works

### Opening a file

1. `ffprobe` reads the file; a video gives its first audio stream.
2. `ffmpeg` decodes it once to raw 32-bit float samples, at the source's rate and
   channel count, into `~/.cache/tape/<hash>/audio.f32` (`src/media.*`).
3. Tape memory-maps that cache. A worker thread builds waveform peaks (the smallest
   and largest sample of every 256 frames), and the waveform fills in as they arrive.

The cache keeps the last 5 files. Before decoding, Tape checks there is enough free
disk space and says so if there isn't.

### The edit list

An edit is an ordered list of *stretches*: the parts of the source that are kept, in
source frames, each with its own volume, mute flag and linear fade
(`src/editlist.*`). Clean voice is one flag for the whole file. Every editing action
(cut, trim, silence, volume, fade) works on a range of output frames, what is heard,
so the window never needs to know where in the source a selection lies.

Undo and redo keep whole snapshots of the list. It is small, and a snapshot can't
drift from the edit it undoes. The current list is saved in the cache as you go, so
reopening a file offers to continue where you left off.

### Playback

`QAudioSink` pulls from an edit reader (`src/editreader.*`) that walks the edit list
over the cached samples and applies volume and fades sample by sample. Each join gets
a short linear crossfade (about 5 ms, never more than half of either stretch), so
cuts never click and the output has exactly the edit list's length. The audio sink is
created on the first play, not at start-up, so it can't slow the window opening.

### Clean voice

ffmpeg renders a cleaned copy of the cache in the background (`src/ffmpeg.*`):

- `afftdn` noise reduction, with its floor set 10 dB above the measured noise floor
  (the level of the quietest tenth of 50 ms windows);
- a high-pass at 80 Hz;
- a measuring `loudnorm` pass, whose gain brings the copy to -16 LUFS.

Until the copy is ready, playback uses the raw audio; then it switches at the same
position. Toggling clean voice compares the two instantly. Export runs a proper
two-pass `loudnorm` over the edited result, with the true peak at most -1.5 dBTP.

### Finding pauses

Pauses are found by loudness, not sample by sample, so the peaks of hiss don't break
a pause apart (`src/pauses.*`). Each 10 ms block is judged on the RMS of the 30 ms
around it. "Quiet" sits a third of the way from the floor (the quietest tenth of
windows) to the loud end (the loudest hundredth), at least 6 and at most 12 dB above
the floor. A loud blip under 60 ms inside a pause doesn't end it. Tape runs this over
the cleaned audio when clean voice is on, otherwise over the raw audio.

Pauses longer than 1.0 s are marked first; applying them shortens each to 0.5 s as
one undo step. Both lengths can be changed.

### Recording

`ffmpeg -f pulse -i default` records the default PipeWire source into a WAV file in
`~/Music/Tape/`, untouched (`src/recorder.*`). A small second copy drives the level
meter. When recording stops, the file opens like any other.

### Export

Tape builds one ffmpeg filter graph from the edit list (`src/exporter.*`): each
stretch trimmed, set to its volume and fade, and joined to the next with the same
crossfade the reader plays, then the clean chain when clean voice is on. ffmpeg writes
to a temporary file in the target folder, which is moved into place only when ffmpeg
succeeds and nothing is there yet. Formats: WAV, FLAC, MP3, Opus and M4A.

## Edit-list format

The window keeps edits, and `tape export --edits` reads them, as JSON. Times are in
seconds:

```json
{
  "version": 1,
  "clean": false,
  "stretches": [
    {"start": 0, "end": 4.2, "gain_db": 0, "mute": false},
    {"start": 5.0, "end": 9.8, "gain_db": -3, "mute": false, "fade_from": 1, "fade_to": 0}
  ]
}
```

- `start` and `end` are positions in the source; `end` is exclusive.
- `gain_db` is the stretch's volume change; `mute` silences it.
- `fade_from` and `fade_to` (0 to 1, default 1) make a straight-line fade across the
  stretch.
- `clean: true` applies clean voice to the export.

Stretches must be in source order, must not overlap, and must lie inside the file.

## Command line

The commands need no window or display (`src/cli.*`). Each exits 0 on success and 1
on failure, and writes errors to stderr; `--json` prints a machine-readable result.

```
tape [open] [file]
tape info <file> [--json]                                   duration, rate, channels, loudness, peak
tape export <file> --edits <edits.json> -o <out> [--json]   apply an edit list
tape clean <file> -o <out> [--loudness -16] [--json]        clean voice on a whole file
tape pauses <file> [--longer-than 1.0] [--json]             list the pauses
```

`TAPE_RECORD_INPUT` replaces the recording's ffmpeg input options, so tests can
record a generated source instead of a microphone.

## Code layout

Everything lives in the flat `src/` folder, as in other Omarchy apps: `Main.qml` is the
window, `backend.*` connects it to the engine, `waveformview.*` draws the waveform,
and `theme.*` and `translator.*` follow Omarchy's theme and language.
`portalfilepicker.*` opens files through the XDG desktop portal.

## Tests

`bin/test` builds Tape and runs three suites offscreen through ctest:

- `tests/core_tests.cpp`: the engine without a window: the edit list and undo, the
  edit reader (checked sample by sample, including crossfades), the export graph and
  files, decoding, the cache, and pause finding.
- `tests/tape_tests.cpp`: the real window driven by keys, the theme, the translator,
  and every translation catalog against the English one.
- `tests/test_cli.py`: the commands, run with no display.

Test audio is always generated by ffmpeg (tones, noise and silence), never real
recordings. CI runs the same tests in an Arch Linux container on every push.

## Translations

The English strings live in `src/i18n/en.json`; every other language has its own
catalog. The other catalogs are machine-made with `scripts/i18n-sync.py` and are not
yet reviewed by native speakers. A missing string shows in English.
