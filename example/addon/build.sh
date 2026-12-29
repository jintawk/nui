#!/bin/sh
# Build the bagdemo addon into a folder that can be copied to Windower's addons folder as it is.
#
#   sh example/addon/build.sh                    -> example/addon/out/bagdemo/
#   NUI_GXX=<g++> sh example/addon/build.sh      pick the compiler
#   BAGDEMO_OUT=<dir> sh example/addon/build.sh  put the folder somewhere else
#
# In an addon of your own the library is the vendored copy (plugin/nui) instead of ../../src, and only
# the compiler line is needed.
set -e
cd "$(dirname "$0")"
GXX="${NUI_GXX:-i686-w64-mingw32-g++}"
OUT="${BAGDEMO_OUT:-out/bagdemo}"
SRC=../../src
mkdir -p "$OUT/libs"
rm -f "$OUT/libs/_bagdemo.dll"      # a failed build leaves no old DLL that looks like a new one
"$GXX" -std=c++17 -O2 -m32 -shared -Wall -Wextra -I"$SRC" \
    BagdemoModule.cpp "$SRC"/*.cpp exports.def \
    -o "$OUT/libs/_bagdemo.dll" -s -static -static-libgcc -static-libstdc++
cp bagdemo.lua ../layer.lua "$OUT/"
echo "built $OUT"
