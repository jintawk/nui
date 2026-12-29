#!/bin/sh
# Assets::load on a made-up install, natively on Linux, with no game files (hd_test.cpp): the same art as an HD
# texture pack stores it, at 2, 4 and 8 times the game's size and in every texture format the loader reads, must
# give the stock atlas, frame recipe and glyphs exactly. windows.h here is a minimal stand-in. Needs only g++. Built
# with AddressSanitizer and UBSan, so a read past the end of a DAT fails the run even where the checks would not.
# The merge of a list's quads runs the same way (merge_test.cpp).
#   sh test/hd_linux/run.sh               build and run both
#   sh test/hd_linux/run.sh --self-test   also a merge with a known fault must be stopped by the sanitizer
set -e
cd "$(dirname "$0")"
OUT="${TMPDIR:-/tmp}/nui_hd_linux"
mkdir -p "$OUT"
g++ -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I. -I../../src \
    hd_test.cpp ../../src/assets.cpp -o "$OUT/hd_test"
"$OUT/hd_test"

merge() {   # merge <exe> [flags...]
    exe="$1"; shift
    g++ -std=c++17 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all "$@" -I. -I../../src \
        merge_test.cpp ../../src/ui.cpp ../../src/assets.cpp -o "$exe"
}
merge "$OUT/merge_test"
"$OUT/merge_test"

[ "$1" = "--self-test" ] || exit 0
merge "$OUT/merge_fault" -DNUI_FAULT_MERGE_ORDER_SHORT
if "$OUT/merge_fault" > "$OUT/merge_fault.log" 2>&1; then
    echo "NOT CAUGHT  NUI_FAULT_MERGE_ORDER_SHORT (log $OUT/merge_fault.log)"; exit 1
elif ! grep -q "heap-buffer-overflow" "$OUT/merge_fault.log"; then
    echo "WRONG CHECK NUI_FAULT_MERGE_ORDER_SHORT: failed, but not with a read past the end (log $OUT/merge_fault.log)"; exit 1
fi
echo "caught      NUI_FAULT_MERGE_ORDER_SHORT by the address sanitizer"
