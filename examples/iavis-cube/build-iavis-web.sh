#!/usr/bin/env bash
# Builds IAVis' WebGPU cube sample to WebAssembly and copies it into spa/iavis/, where the
# IAVisCube example's page loads it from.
#
# Needs git, CMake, Ninja and an activated emsdk (https://emscripten.org, the same 7.0.1 that
# IAVis' own CI uses: `./emsdk install 7.0.1 && ./emsdk activate 7.0.1 && source ./emsdk_env.sh`).
#
# The build is single-threaded (AUXID_WASM_THREADS=OFF): a threaded one needs a cross-origin
# isolated page, and LaVista does not send the COOP/COEP headers that takes.
set -euo pipefail

IAVIS_COMMIT=84b98cb78ef36e8d730548f6cb231def41a68cd5

here="$(cd "$(dirname "$0")" && pwd)"
work="${IAVIS_WORK_DIR:-$here/.iavis-build}"
out="$here/spa/iavis"

command -v emcmake >/dev/null || { echo "emcmake not found: activate emsdk first (source emsdk_env.sh)" >&2; exit 1; }

if [ ! -d "$work/.git" ]; then
  git clone https://github.com/auxid-org/IAVis.git "$work"
fi
git -C "$work" fetch --quiet origin "$IAVIS_COMMIT"
git -C "$work" checkout --quiet "$IAVIS_COMMIT"
git -C "$work" submodule update --init --recursive --quiet

embuilder build sysroot emdawnwebgpu
cd "$work"
emcmake cmake --preset IAVis-wasm32-emscripten -DAUXID_WASM_THREADS=OFF
cmake --build --preset IAVis-wasm32-emscripten --config Release --target iavis-webgpu-cube-page

bin="$work/out/build/IAVis-wasm32-emscripten/bin/Release"
mkdir -p "$out"
cp "$bin/iavis-webgpu-cube.mjs" "$bin/iavis-webgpu-cube.wasm" "$bin/iavis-canvas.js" "$out/"
echo "IAVis web files are in $out"
