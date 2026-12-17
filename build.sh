#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
ZIG="${ZIG:-zig}"
BUILD_TAG="${CUTSCENE_TURBO_BUILD:-0.5.0-20261217}"

echo "Using zig $("$ZIG" version)"

OWNED_BUILD_DIR=0
if [[ -z "${BUILD_DIR:-}" ]]; then
  BUILD_DIR="$(mktemp -d)"
  OWNED_BUILD_DIR=1
else
  mkdir -p "$BUILD_DIR"
fi
cleanup() {
  if [[ "$OWNED_BUILD_DIR" -eq 1 && -n "${BUILD_DIR:-}" ]]; then
    rm -rf "$BUILD_DIR"
  fi
}
trap cleanup EXIT

# Compile C dependencies (MinHook + Sonic + PFFFT)
for src in \
  third_party/minhook/src/buffer.c \
  third_party/minhook/src/hook.c \
  third_party/minhook/src/trampoline.c \
  third_party/minhook/src/hde/hde64.c; do
  "$ZIG" cc -target x86_64-windows-gnu -O2 \
    -I"$ROOT/third_party/minhook/include" \
    -c "$ROOT/$src" -o "$BUILD_DIR/$(basename "$src" .c).o"
done

"$ZIG" cc -target x86_64-windows-gnu -O2 -DSONIC_USE_SIN \
  -I"$ROOT/third_party/sonic" \
  -c "$ROOT/third_party/sonic/sonic.c" -o "$BUILD_DIR/sonic.o"

for src in \
  third_party/bungee/pffft/pffft.c \
  third_party/bungee/pffft/fftpack.c; do
  "$ZIG" cc -target x86_64-windows-gnu -O2 -ffast-math -fno-finite-math-only \
    -I"$ROOT/third_party/bungee/pffft" \
    -c "$ROOT/$src" -o "$BUILD_DIR/$(basename "$src" .c).o"
done

# Compile Bungee C++20 sources (MPL-2.0)
BUNGEE_OBJS=()
for src in "$ROOT"/third_party/bungee/src/*.cpp; do
  obj="$BUILD_DIR/bungee_$(basename "$src" .cpp).o"
  "$ZIG" c++ -target x86_64-windows-gnu -O2 -std=c++20 -fwrapv -DNDEBUG \
    -DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -DBUNGEE_VERSION="\"$BUILD_TAG\"" \
    -DEIGEN_DONT_PARALLELIZE=1 \
    -I"$ROOT/third_party/bungee" \
    -I"$ROOT/third_party/bungee/eigen" \
    -I"$ROOT/third_party/bungee/pffft" \
    -c "$src" -o "$obj"
  BUNGEE_OBJS+=("$obj")
done

COMMON_OBJS=(
  "$BUILD_DIR/buffer.o" "$BUILD_DIR/hook.o" "$BUILD_DIR/trampoline.o" "$BUILD_DIR/hde64.o"
  "$BUILD_DIR/sonic.o" "$BUILD_DIR/pffft.o" "$BUILD_DIR/fftpack.o"
  "${BUNGEE_OBJS[@]}"
)

# Compile and link version.dll and dwmapi.dll (pure Win32/COM proxy + clock + zero-pump-thread WASAPI + HUD)
"$ZIG" c++ -target x86_64-windows-gnu -shared -O2 -std=c++20 -DNDEBUG \
  -DCUTSCENE_TURBO_BUILD="\"$BUILD_TAG\"" \
  -DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -DEIGEN_DONT_PARALLELIZE=1 \
  -I"$ROOT/src" \
  -I"$ROOT/third_party/minhook/include" \
  -I"$ROOT/third_party/sonic" \
  -I"$ROOT/third_party/signalsmith-stretch" \
  -I"$ROOT/third_party/bungee" \
  "$ROOT/src/version_proxy.cpp" \
  "$ROOT/src/version.def" \
  "${COMMON_OBJS[@]}" \
  -o "$ROOT/version.dll" \
  -lgdiplus -lgdi32 -lole32 -lwinmm -s

"$ZIG" c++ -target x86_64-windows-gnu -shared -O2 -std=c++20 -DNDEBUG \
  -DCUTSCENE_TURBO_BUILD="\"$BUILD_TAG\"" \
  -DCUTSCENE_TURBO_PROXY_DWMAPI \
  -DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -DEIGEN_DONT_PARALLELIZE=1 \
  -I"$ROOT/src" \
  -I"$ROOT/third_party/minhook/include" \
  -I"$ROOT/third_party/sonic" \
  -I"$ROOT/third_party/signalsmith-stretch" \
  -I"$ROOT/third_party/bungee" \
  "$ROOT/src/version_proxy.cpp" \
  "$ROOT/src/dwmapi.def" \
  "${COMMON_OBJS[@]}" \
  -o "$ROOT/dwmapi.dll" \
  -lgdiplus -lgdi32 -lole32 -lwinmm -s

shasum -a 256 "$ROOT/version.dll" "$ROOT/dwmapi.dll"
