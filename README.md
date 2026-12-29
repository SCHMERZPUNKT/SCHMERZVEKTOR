# SCHMERZVEKTOR

![The plugin editor](docs/ui.png)

*The editor, with the instrument's own screen left blank here.*

A personal, educational project: run a hybrid hardware synthesiser's own firmware (a 32-bit ARM Linux userland) under
emulation and put it in a plugin. Free software under the [GNU AGPL v3](LICENSE); see [License](#license). It is not
affiliated with or endorsed by any hardware maker.

No firmware, image, binary or asset from the manufacturer is included or has ever been committed. You supply the firmware
image yourself, from the one the manufacturer publishes, and you are responsible for having the right to use it; the project
only reads it, and unpacks it to a directory outside this repository (`~/.local/share/SCHMERZVEKTOR/`). The manufacturer's
name, logo and branding are not used in the plugin or its UI, and the panel artwork here is drawn for this project.

## Status: a working plugin, tested headlessly only

Nothing has been run in a DAW. What has been run, and what was found:

- The instrument's own Linux userland runs under Dynarmic (ARMv8 AArch32 with NEON) with a Linux syscall layer written
  here (`src/userland.cpp`).
- Its audio, graphics, image and font libraries are replaced by small generated libraries whose calls the host implements
  (`stubs/guestlibs.s`, `src/jack_hle.cpp`, `src/sdl_hle.cpp`).
- `sv::Engine` wraps it for a plugin. The JUCE plugin is in `plugin/`.
- A rendered note is bit-identical from run to run and with either graphics layer; the pitch is right; presets load by touch.
- Speed, one Apple-silicon Mac under heavy load: the audio path needs about 2.2 ms per 2.67 ms of audio and a look-ahead buffer
  (21 to 171 ms, default 43 ms) absorbs the stalls; underruns still happened in some runs at the shorter settings.

Not done or not checked: the DAW, AU validation, the standalone app, the mouse in the editor, the host tempo in a real DAW, MIDI output, several instances. The NEON check covers
translation only; the output was never compared with a real device.

## The plugin

`SCHMERZVEKTOR` is a JUCE 8 synth plugin (VST3, AU, standalone; stereo out, MIDI in). Its editor is the instrument's front panel
with its 800x480 touchscreen in the middle (the mouse is a finger) and a piano under it; the window scales. The instrument runs inside the plugin; the
filesystem it runs from is the one `scripts/extract-rootfs.sh` makes, chosen once with the editor's `folder` button (default
`~/.local/share/SCHMERZVEKTOR/rootfs`, or `$SCHMERZVEKTOR_ROOTFS`). Nothing of the manufacturer's is inside the plugin.

- Latency: the engine renders 1024 to 8192 frames ahead (21 to 171 ms, default 43 ms, `latency` button); the plugin reports it to the host. A "direct" choice renders nothing ahead: zero latency and the host's CPU meter then shows the load, but no safety buffer. The status line shows the instrument's own load. Bounce, freeze and export are repeatable and independent of the host's block size.
- Start-up takes about 2 s (the instrument boots, then plays a chord to itself to warm up).
- Presets: a library browser (LIBRARY pill in the top bar) with the instrument's 150 factory presets, your own and any folders you add; search, favourites, import of preset files or the instrument's USB backup zip. Every preset loads through one scratch slot, so the plugin always knows which is loaded, and the instrument's own preset page is blocked. The library is also the host's program list, and the chosen preset is saved with the project. Saving sounds is not possible. See.
- State: the files the instrument keeps under its `/tmp` (its settings and the presets saved in it) are saved with the project.
  Unsaved changes to the current sound are only in its memory and are **not** saved: store them as a preset on the instrument.
- What you can do from the plugin: play it (MIDI, the piano); use its front panel, laid out like the hardware (25 encoders, 7
  switches, 4 buttons and the LEDs: drag a knob up or down, click a switch, press a button); use its touchscreen (presets, the orbit
  pad, selectors); and automate ten knobs as host parameters. The panel's layout was taken from a photo of the hardware, with controls
  drawn here. See and.
- Tempo: the instrument is set to follow MIDI clock and the plugin sends it from the host's tempo (120 when the host gives none). Start/Stop are not sent, and Tap on the panel has no effect. Not done: MPE
  testing, front-panel (hardware controller) input.

## Build and run

    brew install cmake ninja            # plus Docker, for unpacking the image
    scripts/fetch-deps.sh               # pinned Dynarmic into external/
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build --target svtrace
    cmake --build build --target SCHMERZVEKTOR_VST3    # also SCHMERZVEKTOR_AU, SCHMERZVEKTOR_Standalone, plugintest
    scripts/extract-rootfs.sh /path/to/firmware.img      # -> ~/.local/share/SCHMERZVEKTOR/rootfs
    build/svtrace ~/.local/share/SCHMERZVEKTOR/rootfs <guest path of the synth program>

For audio: `SV_JACK_SECONDS=5 SV_NOTE=60 SV_EXT=1 SV_WAV=out.wav build/svtrace ...` pulls five seconds and writes a
32-bit float WAV (`SV_JACK_FREE=1` runs faster than real time to measure speed; `SV_PROF=1` prints where the guest
spends time). `SV_NOTE` is a comma list; `SV_EXT=1` sends to the external MIDI input.

For the screen: `SV_SHOT=2,5` saves PNGs of the screen at those seconds and `SV_TOUCH="3:680,337:0.4"` taps (680,337)
at 3 s for 0.4 s (`x:y` in 800x480 screen pixels), both into `~/.local/share/SCHMERZVEKTOR/shots`. `SV_GUEST_SDL=1`
runs the guest's own graphics libraries instead of ours.

`svtrace` prints one line per syscall to stderr (`SV_QUIET=1` silences it). Guest stdout goes to stdout. The guest's
writable `/tmp` and `/run` live in `~/.local/share/SCHMERZVEKTOR/run`.

The version is set once, in `project(... VERSION x.y.z)` in `CMakeLists.txt`; the bundle, the top bar (`vX.Y.Z`; hover it for the exact build, `git describe`) and the changelog follow it. To release: bump it, move the changelog's Unreleased entries under it, commit, tag `vX.Y.Z`. See [CHANGELOG.md](CHANGELOG.md).

## License

SCHMERZVEKTOR is licensed under the [GNU Affero General Public License v3.0](LICENSE), which is also what JUCE is used under here.
Other code it builds with keeps its own licence: [Dynarmic](https://github.com/azahar-emu/dynarmic) (0BSD) and its bundled libraries,
and the stb headers (public domain). They are fetched by `scripts/fetch-deps.sh`, not stored in this repository. The firmware you
supply is not covered by this licence and is not part of this repository.
