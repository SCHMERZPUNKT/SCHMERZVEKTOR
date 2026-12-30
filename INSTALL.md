# Installing SCHMERZVEKTOR (instructions for a person or a coding agent)

macOS on Apple silicon only. The result is a VST3 in `~/Library/Audio/Plug-Ins/VST3/` and the instrument's root filesystem,
unpacked from a firmware image **you supply**, in `~/.local/share/SCHMERZVEKTOR/rootfs`.

## Rules for whoever follows this

- The firmware image is the instrument manufacturer's, and it is not in this repository. Use the image the user gives you
  (published by the manufacturer). Do not download one from anywhere else.
- Never put the image, anything unpacked from it, or any binary built from it inside this repository. The scripts below refuse to
  unpack into the repository, and `.gitignore` excludes `*.img` and `rootfs/`.
- If the image turns out to be encrypted, or needs a licence check or anything else to be defeated to read it, stop and tell the user.
  Do not work around it.
- Only firmware 2.9.1 has been tested. A different version may boot but the knob read-back can be wrong.

## 1. Prerequisites

    brew install cmake ninja
    # Docker Desktop, running: macOS cannot read the image's ext4 partition, so the unpack step uses an Alpine container
    xcode-select --install              # compiler, if not already present

## 2. Get and build

    git clone https://github.com/SCHMERZPUNKT/SCHMERZVEKTOR.git
    cd SCHMERZVEKTOR
    scripts/fetch-deps.sh               # pinned Dynarmic, stb headers and JUCE 8.0.15 into external/ (needs the network)
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
    cmake --build build --target SCHMERZVEKTOR_VST3 plugintest

The first build takes several minutes. The VST3 is `build/SCHMERZVEKTOR_artefacts/Release/VST3/SCHMERZVEKTOR.vst3`.

## 3. Unpack the firmware image

    scripts/extract-rootfs.sh /path/to/the-firmware.img

This reads the image read-only and writes about 175 MB to `~/.local/share/SCHMERZVEKTOR/rootfs` (give a second argument for
another folder, outside the repository; it must be empty). The plugin looks there by default. For another place, use the
`folder` button in the editor, or set `SCHMERZVEKTOR_ROOTFS` in the host's environment.

Check that it unpacked: `~/.local/share/SCHMERZVEKTOR/rootfs/root/vector/bin/` should exist.

## 4. Install

    VST3=build/SCHMERZVEKTOR_artefacts/Release/VST3/SCHMERZVEKTOR.vst3
    codesign --force --sign - "$VST3"                    # ad-hoc signature; Apple silicon will not load an unsigned bundle
    mkdir -p ~/Library/Audio/Plug-Ins/VST3
    rm -rf ~/Library/Audio/Plug-Ins/VST3/SCHMERZVEKTOR.vst3
    cp -R "$VST3" ~/Library/Audio/Plug-Ins/VST3/

Rescan plugins in the host. Starting takes about 2 seconds (the instrument boots, then plays a chord to itself to warm up).

## 5. Check it works

Headless, without a DAW:

    build/plugintest_artefacts/Release/plugintest ~/Library/Audio/Plug-Ins/VST3/SCHMERZVEKTOR.vst3 /tmp/sv

Expected: it loads, plays middle C (fundamental about 262 Hz, peak above 0.1), and a restored instance reproduces its saved state.
If the status line in the plugin's top bar says "no instrument filesystem at ...", the rootfs path is wrong (step 3).

## Moving a build to another Mac

Copy the `.vst3` and run step 3 there, with that person's own copy of the image. The bundle is only ad-hoc signed: after copying,
clear the quarantine flag with `xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/SCHMERZVEKTOR.vst3`.

## Not tested

A real DAW session on a fresh machine from these steps, Intel Macs, and any firmware other than 2.9.1.
