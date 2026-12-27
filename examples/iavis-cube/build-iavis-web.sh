#!/usr/bin/env bash
# Builds IAVis' cube sample to WebAssembly, for WebGPU and for WebGL 2, and copies both into spa/iavis/, where the
# IAVisCube example's page loads it from.
#
# Needs git, CMake, Ninja and an activated emsdk (https://emscripten.org, the same 7.0.1 that
# IAVis' own CI uses: `./emsdk install 7.0.1 && ./emsdk activate 7.0.1 && source ./emsdk_env.sh`).
#
# The build is single-threaded (AUXID_WASM_THREADS=OFF): a threaded one needs a cross-origin
# isolated page, and LaVista does not send the COOP/COEP headers that takes.
set -euo pipefail

IAVIS_COMMIT=4773cb7770d3e83f640a17ed2373c1da17519dd4

here="$(cd "$(dirname "$0")" && pwd)"
work="${IAVIS_WORK_DIR:-$here/.iavis-build}"
out="$here/spa/iavis"

command -v emcmake >/dev/null || { echo "emcmake not found: activate emsdk first (source emsdk_env.sh)" >&2; exit 1; }

if [ ! -d "$work/.git" ]; then
  git clone https://github.com/auxid-org/iavis.git "$work"
fi
git -C "$work" fetch --quiet origin "$IAVIS_COMMIT"
git -C "$work" checkout --quiet "$IAVIS_COMMIT"
git -C "$work" submodule update --init --recursive --quiet

embuilder build sysroot emdawnwebgpu
cd "$work"
mkdir -p "$out"

# One build for WebGPU, and one for the webviews without it.
for api in webgpu webgl2; do
  preset=IAVis-wasm32-emscripten
  [ "$api" = webgl2 ] && preset=IAVis-wasm32-emscripten-webgl2
  emcmake cmake --preset "$preset" -DAUXID_WASM_THREADS=OFF
  cmake --build --preset "$preset" --config Release --target "iavis-$api-cube-page"
  bin="$work/out/build/$preset/bin/Release"
  cp "$bin/iavis-$api-cube.mjs" "$bin/iavis-$api-cube.wasm" "$bin/iavis-canvas.js" "$out/"
done
echo "IAVis web files are in $out"
