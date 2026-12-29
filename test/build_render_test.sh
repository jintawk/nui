#!/bin/sh
# The shared texture cache through the whole renderer (nui design E1, E2, E3c, E4, E5, E7, E8, E11; step
# 5b), 32-bit MinGW. Called by build_test.sh; runs alone too:
#   sh test/build_render_test.sh                  build + run test_render.exe
#   NUI_STRESS_SECONDS=90 sh test/build_render_test.sh   the stress test (st) for that long, not 5 s
#   sh test/build_render_test.sh --self-test      also build the library once per NUI_FAULT_* and
#                                                           require each variant to fail its target test
#   sh test/build_render_test.sh --update-golden  rewrite golden_fmt.json (after bumping a kFmt in
#                                                           src/cache.hpp, or after a game update changed the DATs)
#
# nuitest.cpp + every src/*.cpp is built as separate module DLLs: nuitest_a/b/c (separate addons
# as far as Windows, UiHook and the cache can tell) and nuitest_z (cache major 99). test_render.exe loads
# them through the stock lua5.1.dll, frames through UiHook's patch of the FFXiMain.dll copy (as shipped) on a
# real D3D8 device (system d3d8; gr (grey, 1.1.0) and the bench also on the game's dgVoodoo D3D8.dll when
# NUI_DGVOODOO points at it, by default the PlayOnline install's if it is dgVoodoo, and gr must pass there).
# lua5.1.dll is the one beside NUI_LUA, else the default Lua install's.
set -e
cd "$(dirname "$0")"
. ./host.sh
GXX="${NUI_GXX:-i686-w64-mingw32-g++}"
OUT="${NUI_TEST_OUT:-${TEMP:-/tmp}/nui_test}/render"
FFXI_COPY="${NUI_FFXI_COPY:?set NUI_FFXI_COPY to a copy of FFXiMain.dll as shipped, outside the install}"
INSTALL="${NUI_FFXI_DIR:-C:\\Program Files (x86)\\PlayOnline\\SquareEnix\\FINAL FANTASY XI\\}"
find_dgvoodoo
LUADLL=
if [ -n "$NUI_LUA" ] && [ -f "$(dirname "$NUI_LUA")/lua5.1.dll" ]; then LUADLL="$(cygpath -w "$(dirname "$NUI_LUA")/lua5.1.dll")"; fi
RUN="${NUI_RUN:-}"
PY="${NUI_PYTHON:-python}"
FLAGS="-std=c++17 -O2 -m32 -Wall -Wextra"
LINK="-static -static-libgcc -static-libstdc++"
export PATH="$(dirname "$GXX"):$PATH"
mkdir -p "$OUT"
cp "$FFXI_COPY" "$OUT/FFXiMain.dll"
"$PY" make_big_png.py "$OUT/big.png" > /dev/null    # pd (1.2.1): a picture that costs a real decode

# lib <dir> <flags...>: every src/*.cpp, compiled in parallel, into <dir>/libnui.a
lib() {
    dir="$1"; shift
    mkdir -p "$dir/obj"
    pids=""
    for f in ../src/*.cpp; do
        b=$(basename "$f" .cpp)
        "$GXX" $FLAGS -DNUI_TEST_CLOCK "$@" -I../src -c "$f" -o "$dir/obj/$b.o" & pids="$pids $!"
    done
    rc=0
    for p in $pids; do wait "$p" || rc=1; done
    [ $rc = 0 ] || return 1
    rm -f "$dir/libnui.a"
    "$AR" rcs "$dir/libnui.a" "$dir"/obj/*.o
}

# build <dir> <flags...>: the library twice (major 1, major 99), the four modules and the driver; fails when any of
# them does. The folder is emptied first: no output of an earlier build can stand in for one that did not compile
build() {
    dir="$1"; shift
    rm -rf "$dir"
    mkdir -p "$dir"
    lib "$dir/m1" "$@" & p1=$!
    lib "$dir/m99" -DNUICACHE_MAJOR=99 "$@" & p2=$!
    "$GXX" $FLAGS "$@" test_render.cpp -o "$dir/test_render.exe" $LINK -lpsapi & p3=$!
    rc=0
    for p in $p1 $p2 $p3; do wait "$p" || rc=1; done
    [ $rc = 0 ] || return 1
    pids=""
    for n in a b c; do
        "$GXX" $FLAGS -DNUI_TEST_CLOCK "$@" -DNUITEST_NAME="\"$n\"" -I../src -shared nuitest.cpp "$dir/m1/libnui.a" \
            -o "$dir/nuitest_$n.dll" $LINK & pids="$pids $!"
    done
    "$GXX" $FLAGS -DNUI_TEST_CLOCK -DNUICACHE_MAJOR=99 "$@" -DNUITEST_NAME='"z"' -I../src -shared nuitest.cpp "$dir/m99/libnui.a" \
        -o "$dir/nuitest_z.dll" $LINK & pids="$pids $!"
    rc=0
    for p in $pids; do wait "$p" || rc=1; done
    return $rc
}

run() {   # run <dir> [args...]
    dir="$1"; shift
    $RUN "$dir/test_render.exe" "$(cygpath -w "$dir")" "$(cygpath -w "$OUT/FFXiMain.dll")" "$INSTALL" "$(cygpath -w "$PWD/fixtures")" \
        --golden "$(cygpath -w "$PWD/golden_fmt.json")" --big "$(cygpath -w "$OUT/big.png")" ${LUADLL:+--lua "$LUADLL"} "$@"
}

echo "== build test_render ($OUT)"
build "$OUT/ok" || { echo "FAIL [build] test_render did not build"; exit 1; }
if [ "$1" = "--update-golden" ]; then
    run "$OUT/ok" --only e7,wt --update-golden
    exit $?
fi
echo "== test_render"
run "$OUT/ok"
if [ -n "$DGV_SKIP" ]; then echo "== dgVoodoo comparison skipped: $DGV_SKIP"; fi
if [ -n "$DGV" ]; then
    echo "== grey (gr) and bench on the game's dgVoodoo D3D8.dll"
    run "$OUT/ok" --only gr,bench --d3d8 "$(cygpath -w "$DGV")" > "$OUT/dgvoodoo.log" 2>&1 || {
        grep -E '^FAIL|^CRASH|test_render:' "$OUT/dgvoodoo.log"; echo "FAIL: gr on dgVoodoo"; exit 1; }
    grep -E '^  16 icons|^  max channel|^  icon|^FAIL|^CRASH|test_render:' "$OUT/dgvoodoo.log"
fi

[ "$1" = "--self-test" ] || exit 0

# fault : the test that must fail with it (a CRASH in that test counts: a double Release frees a live texture)
FAULTS="KEY_HAS_MODULE:e1 KEY_HAS_MODULE:e4 DETACH_KEEPS_BITS:e2 DOUBLE_RELEASE:e2 NO_GEN_CHECK:e5 MAJOR_SHARED:e3c
NO_FALLBACK:e8 ICON_PIXEL:fmt PICTURE_PIXEL:fmt WT1_CASE:wt FRAME_BELOW:fr FRAME_ALPHA:fb FRAME_BLEND:fb TITLE_OLD:ti GREY_NO_RESTORE:gr GREY_STICKY:gr NO_FPU_PRESERVE:fpu
BB_ALWAYS:bb BB_NO_FALLBACK:bb VC_NO_KEY:vc VC_NO_SCALE:vc VC_NO_TEXGEN:vc LP_IGNORE_CLIP:lp SCROLL_NO_CULL:lp SCROLL_STALE:lp SCROLL_FONT_STALE:lp SCROLL_ICON_POINT:pg RENDER_READS:ic BUILD_IN_LOCK:lk
BUILD_IN_PLACE:lk NO_HOLD:pd HOLD_NO_BIT:pd ALWAYS_DECODE:pd SYNC_DECODE:pd NO_LUA_WAIT:pd THREAD_NO_REF:pd
NO_LOCK_LEAVE:ex CREATE_THROWS_THROUGH:ex LOAD_LEAKS:ex RELEASE_ON_LUA:rt NO_FINAL_PASS:rt
STICKY_UPLOAD:rv NO_STREAM_RESTORE:rv HANDLES_RESTART:rv STOP_WAITS_DECODE:tl
ICON_LUA_READS:ir ICON_AFTER_PICS:ir STOP_KEEPS_ICONS:ir ICON_DAT_STICKY:ir NO_CREATE_CAP:cp CAP_STARVES:cp CAP_OFFLINE:cp NO_FILL_CAP:cp
PAGE_NO_GUTTER:pg PAGE_NO_CLEAR:pg PAGE_EVICT_DRAWN:pg PAGE_KEEP_ON_DEVICE:pg PAGE_NO_IDLE:pg SCALE_TIES:sc NUDGE_WHOLE:sc THIN_LOST:th MERGE_FIT:th STALE_ORDER:th SCROLL_NO_ORDER:th FIT_OVER_ART:th
ORDER_NOT_JOINED:od ORDER_NOT_LIVE:od ORDER_UNCHECKED:od ORDER_FORGOTTEN:od
VIEW_F_ONE:mo VIEW_F_ANY:mo MOUSE_UI_PX:mo NO_CLOSE_GUARD:cl CLOSE_NO_WAIT:cl GUARD_ONCE:cl
ORDER_SLOW:ss ICON_DONE_KEPT:bk LP_HALF_MOVED:lp JOB_LOST:ex PAGE_NO_TIME:cp"
# system fonts (font_render.hpp)
FAULTS="$FAULTS FONT_ALPHA:fmt FONT_STRETCH:tf FONT_NO_SNAP:tf FONT_SHADOW_OVER:tf FONT_ADD_IGNORED:tf FONT_ADD_SHADOW:tf FONT_ADV_TARGET:tf FONT_SHARP_ALWAYS:tf FONT_RENDER_RASTER:ts
FONT_LUA_RASTER:ts FONT_QUEUE_LAST:ts FONT_TRUST_HIT:ts FONT_NO_FOLLOW:ts FONT_TEX_FREE:ts FONT_BAD_STAYS:ts FONT_RETRY_ALWAYS:ts"
# want <fault:test>: the words of the check that is about the fault, as a grep pattern. A test has other checks, some of
# them times that a busy machine misses, and a failure of one of those proves nothing about the fault. Nothing here:
# any check of the test
want() {
    case "$1" in
    KEY_HAS_MODULE:e1) echo 'atlas pointers' ;;
    KEY_HAS_MODULE:e4) echo '\[e4\]' ;;
    DETACH_KEEPS_BITS:e2) echo 'live cache entries left' ;;
    DOUBLE_RELEASE:e2) echo 'released 2 times\|CRASH in e2' ;;
    NO_GEN_CHECK:e5) echo "old device's atlas\|CRASH in e5" ;;
    MAJOR_SHARED:e3c) echo 'no mapping of its own' ;;
    NO_FALLBACK:e8) echo 'full table' ;;
    ICON_PIXEL:fmt) echo 'icon.hash pixels changed' ;;
    PICTURE_PIXEL:fmt) echo 'picture.hash pixels changed' ;;
    FONT_ALPHA:fmt) echo 'font.hash pixels changed' ;;
    WT1_CASE:wt) echo 'edge rows do not repeat' ;;
    FRAME_BELOW:fr) echo 'drawn outside its rectangle' ;;
    FRAME_ALPHA:fb) echo 'x alpha model' ;;
    FRAME_BLEND:fb) echo 'blended, not added' ;;
    TITLE_OLD:ti) echo 'title' ;;
    GREY_NO_RESTORE:gr) echo 'not restored' ;;
    GREY_STICKY:gr) echo 'colour icon differs' ;;
    NO_FPU_PRESERVE:fpu) echo 'single-precision FPU' ;;
    BB_ALWAYS:bb) echo 'draws for one frame' ;;
    BB_NO_FALLBACK:bb) echo 'no fallback' ;;
    VC_NO_KEY:vc) echo 'a changed list' ;;
    VC_NO_SCALE:vc) echo 'the scale-1 vertices' ;;
    VC_NO_TEXGEN:vc) echo 'stale UVs' ;;
    LP_IGNORE_CLIP:lp) echo 'a changed clip was ignored' ;;
    SCROLL_NO_CULL:lp) echo 'are in the clip' ;;
    SCROLL_STALE:lp) echo "with the old one's boxes" ;;
    SCROLL_FONT_STALE:lp) echo 'F: scrolled with the boxes' ;;
    RENDER_READS:ic) echo 'read on the render thread' ;;
    BUILD_IN_LOCK:lk) echo 'the worker holds the lock while it builds' ;;
    BUILD_IN_PLACE:lk) echo ' torn frames\|CRASH in lk' ;;
    NO_HOLD:pd) echo 'the picture a holds was swept' ;;
    HOLD_NO_BIT:pd) echo 'the picture a holds was swept' ;;
    ALWAYS_DECODE:pd) echo 'a picture b holds: holds / decodes' ;;
    SYNC_DECODE:pd) echo 'first load: decodes on the Lua thread 1' ;;
    NO_LUA_WAIT:pd) echo 'a frame on the Lua thread right after tex_load' ;;
    THREAD_NO_REF:pd) echo 'CRASH in pd' ;;
    NO_LOCK_LEAVE:ex) echo 'a lock the throwing Lua call kept' ;;
    CREATE_THROWS_THROUGH:ex) echo 'after the throwing create\|CRASH in ex' ;;
    LOAD_LEAKS:ex) echo 'one leaked' ;;
    RELEASE_ON_LUA:rt) echo 'was not left for the render thread' ;;
    NO_FINAL_PASS:rt) echo 'gave back on the Lua thread' ;;
    STICKY_UPLOAD:rv) echo 'sticky failure' ;;
    NO_STREAM_RESTORE:rv) echo 'stream 0 after a draw' ;;
    HANDLES_RESTART:rv) echo 'a handle after stop() and start()' ;;
    STOP_WAITS_DECODE:tl) echo 'for a decode in progress' ;;
    ICON_LUA_READS:ir) echo 'read 1 on the Lua thread' ;;
    ICON_AFTER_PICS:ir) echo 'waited for every queued picture' ;;
    STOP_KEEPS_ICONS:ir) echo 'still being cut' ;;
    ICON_DAT_STICKY:ir) echo 'that could not be opened once' ;;
    NO_CREATE_CAP:cp) echo '100 textures in one draw' ;;
    CAP_STARVES:cp) echo 'over the byte limit never appears' ;;
    CAP_OFFLINE:cp) echo 'on the Lua thread was limited' ;;
    NO_FILL_CAP:cp) echo 'icons on pages: \(6[5-9]\|[7-9][0-9]\|[1-9][0-9][0-9]\) put in one draw' ;;   # any count over the 64 a draw may fill: how many have arrived by the first draw is timing
    PAGE_NO_GUTTER:pg) echo 'differ from one texture per icon' ;;
    PAGE_NO_CLEAR:pg) echo 'px of the former ones' ;;
    PAGE_EVICT_DRAWN:pg) echo 'cells the first one draws' ;;
    PAGE_KEEP_ON_DEVICE:pg) echo 'not drawn again on a new device' ;;
    PAGE_NO_IDLE:pg) echo 'pages left with nothing drawn' ;;
    SCROLL_ICON_POINT:pg) echo 'scrolled grids differ' ;;
    SCALE_TIES:sc) echo 'off their texel column' ;;
    NUDGE_WHOLE:sc) echo 'at the whole scale' ;;
    THIN_LOST:th) echo 'not both drawn' ;;
    MERGE_FIT:th) echo 'hidden by a picture' ;;
    STALE_ORDER:th) echo 'scrolled layers of framed pictures differ' ;;
    SCROLL_NO_ORDER:th) echo 'scrolled layers of framed pictures differ' ;;
    FIT_OVER_ART:th) echo 'of the pictures they surround' ;;
    ORDER_NOT_JOINED:od) echo 'a at 5 (set before start)' ;;
    ORDER_NOT_LIVE:od) echo 'b to 6 while running' ;;
    ORDER_UNCHECKED:od) echo ') was taken' ;;
    ORDER_FORGOTTEN:od) echo 'stopped: order() is 0' ;;
    VIEW_F_ONE:mo) echo 'false, 4.2) returned true 1,' ;;
    VIEW_F_ANY:mo) echo 'true, 0/0) was taken' ;;
    MOUSE_UI_PX:mo) echo 'a click on the middle' ;;
    NO_CLOSE_GUARD:cl) echo 'while the render thread was in its draw' ;;
    CLOSE_NO_WAIT:cl) echo "while its dispatcher was in the neighbour's draw" ;;
    GUARD_ONCE:cl) echo 'a state that started after another one closed' ;;
    ORDER_SLOW:ss) echo 'times one at scale 1' ;;
    ICON_DONE_KEPT:bk) echo 'without a draw kept' ;;
    LP_HALF_MOVED:lp) echo 'the same step again after one without memory' ;;
    JOB_LOST:ex) echo 'that could not be queued never came' ;;
    PAGE_NO_TIME:cp) echo '100 slow cuts in' ;;
    # system fonts (font_render.hpp)
    FONT_STRETCH:tf) echo 'px, want 16' ;;
    FONT_NO_SNAP:tf) echo 'px wrong' ;;
    FONT_SHADOW_OVER:tf) echo 'on window type' ;;
    FONT_ADD_IGNORED:tf) echo 'added text on ' ;;
    FONT_ADD_SHADOW:tf) echo 'the shadow of added text on ' ;;
    FONT_ADV_TARGET:tf) echo 'font_w' ;;
    FONT_RENDER_RASTER:ts) echo 'with Lua idle for 4 s' ;;
    FONT_LUA_RASTER:ts) echo 'pages drawn on the decode, Lua' ;;
    FONT_QUEUE_LAST:ts) echo 'pictures were ready before the page' ;;
    FONT_TRUST_HIT:ts) echo 'a page of the wrong size' ;;
    FONT_NO_FOLLOW:ts) echo 'one change of size' ;;
    FONT_SHARP_ALWAYS:tf) echo 'sharp of 64 and 48 units' ;;
    FONT_BAD_STAYS:ts) echo 'a page that failed once' ;;
    FONT_RETRY_ALWAYS:ts) echo 'a page that failed: pages and opens' ;;
    FONT_TEX_FREE:ts) echo 'tex_free took a font' ;;
    esac
}
echo "== render self-test: every fault variant must fail its target test, by the check that is about it"
caught=0; missed=0; built=" "
for ft in $FAULTS; do
    f="${ft%%:*}"; t="${ft##*:}"
    dir="$OUT/fault_$f"
    case "$built" in *" $f "*) ;; *) build "$dir" "-DNUI_FAULT_$f" > "$dir.build.log" 2>&1 || { cat "$dir.build.log"; echo "FAIL [build] NUI_FAULT_$f did not build"; exit 1; }; built="$built$f " ;; esac
    if run "$dir" --only "$t" > "$dir/$t.log" 2>&1; then
        echo "NOT CAUGHT  NUI_FAULT_$f by $t (log $dir/$t.log)"; missed=$((missed + 1))
    else
        why=$(grep -E "^FAIL \[$t\]|^CRASH" "$dir/$t.log" | grep -m1 -e "$(want "$ft")" || true)
        if [ -z "$why" ]; then
            echo "WRONG CHECK NUI_FAULT_$f: failed, but not by [$t] $(want "$ft"): $(grep -m1 -E '^FAIL|^CRASH' "$dir/$t.log")"; missed=$((missed + 1))
        else
            echo "caught      NUI_FAULT_$f by $t: $(echo "$why" | cut -c1-150)"; caught=$((caught + 1))
        fi
    fi
done
echo "render self-test: $caught caught, $missed missed"
[ "$missed" -eq 0 ]
