# Changelog

The version is set once, in `project(... VERSION x.y.z)` in `CMakeLists.txt`; the plugin bundle, the label in the top bar and this file follow it.
Each build also records `git describe` (tag, commits since it, hash, `-dirty` if there were uncommitted changes), shown as the tooltip on the
version label. To release: bump the version, move the Unreleased entries under it here, commit, and tag it `vX.Y.Z`.

## Unreleased

- Tempo follows the host: MIDI clock is sent from the host's tempo and the instrument is set to receive it (Tap on the panel no longer sets the tempo).
- Clicking the bottom-right corner of the screen (where the instrument's preset-page icon is) opens and closes the library.
- Only the VST3 is built now (the AU and standalone formats are dropped).
- KEYBOARD pill in the top bar shows or hides the piano; the window shrinks or grows by its height and the choice is remembered.
- New front panel from the design canvas: rendered chassis, sprite knobs (own viewing angle and knurl frames per knob), switches, buttons, LEDs with glow, the logo lockup, and a
  rendered piano with pressed/hover states. Artwork is in `plugin/art` and built into the plugin. Knob pointers follow the instrument's value; the five knobs that drive
  sets of bars on the screen have none.
- Preset library: factory presets from the instrument's own folder, a library folder (`~/Documents/SCHMERZVEKTOR`) and added sources, in a browser panel (search, source filter,
  favourites, import of preset files and the USB backup zip) like the other SCHMERZPUNKT plugin's. All presets load through one scratch slot (the instrument is served the
  chosen text as its preset 150, selected with bank 2 / program 49); the instrument's own preset page is blocked; host programs and project state follow the library.
  Replaces the PRESET menu and the bank-select addressing.
- Renamed from SCHMERZVECTOR to SCHMERZVEKTOR: the plugin, its bundle and codes (hosts see a new plugin; projects made with the old one will not find it), the
  data folder `~/.local/share/SCHMERZVEKTOR`, the settings folder, the `SCHMERZVEKTOR_ROOTFS` and `SCHMERZVEKTOR_LATENCY` variables, and the repository.

## 0.1.0

The first working plugin, tested headlessly and not in a DAW (see the README for what was and was not checked).

- `svtrace`: headless user-mode runner. Loads an ARM Linux program and its dynamic loader from an unpacked root
  filesystem, runs them on Dynarmic (ARMv8 mode), and logs every syscall. Implemented: brk/mmap/mprotect, files and
  directories-as-paths (read-only root, writable `/tmp` and `/run`), threads via `clone`, futexes, `vfork`-style
  `clone` with `execve` answered from a command table, poll/sleep/clock calls, and the ARM thread pointer.
- `scripts/fetch-deps.sh` (pinned Dynarmic), `scripts/extract-rootfs.sh` (unpacks the image's root filesystem outside
  the repo; verified identical to a manual extraction).
- Notes: what the first headless boots showed.
- Audio: the guest's audio-server client library is replaced by a generated stub (`stubs/libjack.s`, assembled with the
  host clang by `scripts/gen-jack-stub.sh`; `src/jack_hle.cpp` writes it as an ELF `.so` and handles its traps). Ports,
  MIDI buffers, activation and a driver thread that runs the process callback on a real guest thread.
- `svtrace` audio driver (`SV_JACK_SECONDS` etc.): pulls blocks, feeds MIDI, times them, writes a WAV, optional PC profiler.
- The guest starts with FPSCR flush-to-zero + default-NaN (`Options::fpscr`), which made rendering 1.7x faster; output was
  bit-identical to the IEEE-mode render for the one patch and note tested.
-
- Screen: the guest's graphics, image and font libraries are replaced by generated stubs (`src/sdl_hle.cpp`): software
  rasteriser, PNG (stb_image), text (stb_truetype), render targets, blend modes. `Process::frame()` hands out the
  presented frame; presentation is paced to 60 fps. `scripts/fetch-deps.sh` also fetches the pinned stb headers.
- Touch: `Process::touchDown/Move/Up` inject Linux multi-touch (protocol B) events; `svtrace` can script taps and screenshots.
-
- `sv::Engine` (src/engine.*): the instrument as a unit: producer thread rendering ahead into a ring buffer, timestamped MIDI,
  screen and touch, JIT warm-up at start, clean stop. `tools/enginetest.cpp` drives it like a host. Process shutdown made
  real (interruptible sleeps and polls, joined threads, wait queues cleared); translated-code cache per thread cut from
  128 MiB to 16 MiB (running footprint 1.5 GB -> 300 MB).
- Plugin (`plugin/`, JUCE 8.0.15): VST3, AU and standalone synth. Output resampled to the host rate, MIDI into the
  instrument's external input, the touchscreen as the editor (mouse = finger) with a piano under it, latency choice,
  instrument filesystem chosen once as a global setting, project state carries the files the instrument writes to its /tmp.
  `tools/plugintest.cpp` hosts the VST3 headlessly.
- Ten host parameters for the knobs that answer to MIDI controllers on the instrument's external input (found by probing,
  the notes); sent when changed and again after the instrument starts. `svtrace` got drag, controller and
  probe scripting (`SV_DRAG`, `SV_CC`, `SV_PROBE`).
- Front panel: encoders 1-25, switches 64-70, buttons 71-74 and the LEDs, over the instrument's panel MIDI ports (`Engine::panel*`);
  knob values read back from the instrument's memory (firmware 2.9.1 addresses). The plugin editor is now a panel laid out like the
  hardware, scaled to the window, with the touchscreen in the middle.
- Load and offline: screen drawing optimised and paced to 30 fps (10 with no editor open; 1.0 -> 0.16 cores); load readout in the status
  line; a "direct" latency choice that renders on demand inside the host's callback so the host's CPU meter shows the load; offline
  renders (declared, or detected by call rate) wait for the instrument's start-up; MIDI is placed on the instrument's own timeline, so
  bounces are bit-identical across host block sizes; the latency test override no longer gets saved.
- Editor: top bar in the style of the other SCHMERZPUNKT plugin (title, status, Latency and Folder pills), above the panel so its buttons work
  (they were covered by it); the piano uses the full width like that plugin's (75 white keys, height 112/1740 of the width, base octave 4).
- Presets: the 150 factory presets as host programs and a PRESET menu (bank select + program change); selection saved with the project.
 
