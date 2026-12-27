#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

# Launch wrapper: PE import detection.
python3 -I tests/test_proxy_detect.py
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT

"${CC:-cc}" -O2 -DSONIC_USE_SIN -Ithird_party/sonic -c third_party/sonic/sonic.c -o "$out/sonic.o"
for src in pffft fftpack; do
  "${CC:-cc}" -O2 -ffast-math -fno-finite-math-only -Ithird_party/bungee/pffft \
    -c "third_party/bungee/pffft/$src.c" -o "$out/$src.o"
done

flags=(-std=c++20 -O2 -DBUNGEE_VISIBILITY= -DBUNGEE_SELF_TEST=0 -DEIGEN_DONT_PARALLELIZE=1 -Ithird_party/bungee)
for src in third_party/bungee/src/*.cpp; do
  "${CXX:-c++}" "${flags[@]}" -fwrapv -DNDEBUG -DBUNGEE_VERSION='"test"' \
    -Ithird_party/bungee/eigen -Ithird_party/bungee/pffft \
    -c "$src" -o "$out/$(basename "$src" .cpp).o"
done

# The suite uses assertions for both setup and validation.
"${CXX:-c++}" "${flags[@]}" -Wall -Wextra -Isrc -Ithird_party/sonic -Ithird_party/signalsmith-stretch \
  tests/test_suite.cpp "$out"/*.o -o "$out/suite" -lm
"$out/suite"
