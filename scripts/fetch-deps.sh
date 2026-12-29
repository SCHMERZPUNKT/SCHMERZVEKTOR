#!/bin/sh
# Fetches the pinned Dynarmic (Azahar fork) with the submodules this project needs.
# Also fetches the stb headers and JUCE.
set -eu
cd "$(dirname "$0")/.."
DYNARMIC_COMMIT=a46601580d5512d324104f985b5f0209dc980ddc
if [ ! -d external/dynarmic ]; then
    git init -q external/dynarmic
    git -C external/dynarmic remote add origin https://github.com/azahar-emu/dynarmic.git
    git -C external/dynarmic fetch -q --depth 1 origin "$DYNARMIC_COMMIT"
    git -C external/dynarmic checkout -q FETCH_HEAD
fi

# The dependency directory may already exist with only some submodules
# populated (for example after an interrupted fetch). Always complete it.
git -C external/dynarmic submodule update -q --init --depth 1 \
    externals/fmt externals/mcl externals/oaknut externals/robin-map \
    externals/xbyak externals/zycore externals/zydis
git -C external/dynarmic/externals/zydis submodule update -q --init --depth 1



# stb_image (PNG decoding), stb_truetype (fonts) and stb_image_write (screenshots): public-domain single headers, pinned.
STB_COMMIT=21866938dc8288aec83f31bb02e655a0d3847cd7
mkdir -p external/stb
for h in stb_image.h stb_truetype.h stb_image_write.h; do
    [ -f "external/stb/$h" ] || curl -fsSL "https://raw.githubusercontent.com/nothings/stb/$STB_COMMIT/$h" -o "external/stb/$h"
done

# JUCE for the plugin (VST3, AU, standalone). Free use of JUCE 8 is under AGPLv3; this project is private and personal.
JUCE_TAG=8.0.15
if [ ! -d external/JUCE ]; then
    git clone -q --depth 1 --branch "$JUCE_TAG" https://github.com/juce-framework/JUCE.git external/JUCE
fi
