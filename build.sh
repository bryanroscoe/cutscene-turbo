#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
ZIG="${ZIG:-zig}"
BUILD_TAG="${CUTSCENE_TURBO_BUILD:-0.3.1-20261215}"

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

# Compile C dependencies (MinHook + Sonic)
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

# Compile and link version.dll and dwmapi.dll (pure Win32/COM proxy + clock + zero-pump-thread WASAPI + HUD)
"$ZIG" c++ -target x86_64-windows-gnu -shared -O2 -std=c++17 \
  -DCUTSCENE_TURBO_BUILD="\"$BUILD_TAG\"" \
  -I"$ROOT/src" \
  -I"$ROOT/third_party/minhook/include" \
  -I"$ROOT/third_party/sonic" \
  -I"$ROOT/third_party/signalsmith-stretch" \
  "$ROOT/src/version_proxy.cpp" \
  "$ROOT/src/version.def" \
  "$BUILD_DIR/buffer.o" "$BUILD_DIR/hook.o" "$BUILD_DIR/trampoline.o" "$BUILD_DIR/hde64.o" \
  "$BUILD_DIR/sonic.o" \
  -o "$ROOT/version.dll" \
  -lgdiplus -lgdi32 -lole32 -lwinmm -s

"$ZIG" c++ -target x86_64-windows-gnu -shared -O2 -std=c++17 \
  -DCUTSCENE_TURBO_BUILD="\"$BUILD_TAG\"" \
  -DCUTSCENE_TURBO_PROXY_DWMAPI \
  -I"$ROOT/src" \
  -I"$ROOT/third_party/minhook/include" \
  -I"$ROOT/third_party/sonic" \
  -I"$ROOT/third_party/signalsmith-stretch" \
  "$ROOT/src/version_proxy.cpp" \
  "$ROOT/src/dwmapi.def" \
  "$BUILD_DIR/buffer.o" "$BUILD_DIR/hook.o" "$BUILD_DIR/trampoline.o" "$BUILD_DIR/hde64.o" \
  "$BUILD_DIR/sonic.o" \
  -o "$ROOT/dwmapi.dll" \
  -lgdiplus -lgdi32 -lole32 -lwinmm -s

shasum -a 256 "$ROOT/version.dll" "$ROOT/dwmapi.dll"
