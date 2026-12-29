#!/bin/sh
# The nui library's own tests (32-bit MinGW i686). Build outputs and the FFXiMain.dll copy go to
# NUI_TEST_OUT (default: a temp folder), never into the repo; the game install is only read
# (assets), never loaded.
#   sh test/build_test.sh [--self-test]
#
# --self-test also builds the module set once per UIHOOK_FAULT_* (a deliberately broken UiHook) and
# requires hook_matrix to fail each one with the FAIL tag of the check aimed at it; then the same for
# the cache's and the renderer's NUI_FAULT_* variants.
#
#   sync.py check    every vendored copy equals src (the consumers' tests call this too)
#   frozen_check.py  the layouts frozen at 1.0.0 (test/frozen/) are still in layout_*.txt, line for line
#   docs_check.py    every Lua call and layer command is in docs/, and none that is gone
#   hook_test.exe    UiHook.h against the real unpacked EndScene wrapper, with a recording stub
#   hook_matrix.exe  UiHook 2 across modules (hook_mod.cpp variants: names, orders, revision 1 as shipped,
#                    revision 2's rule, revision 3, a stand-in for 4, a module that cannot find the wrapper, one whose DllMain does not unregister, a pre-release ABI 1
#                    module), every load/unload order of 2 and 3 modules, the frozen layout
#                    (layout_uihook.txt)
#   cr_testhost.dll  the Lua test host consumers use (a real D3D8 device on a hidden window, frames
#                    through the patched wrapper, any other address refused); built here, used by the consumers' Lua tests
#   build_cache_test.sh   NuiCache.h alone (test_cache.exe: fake and real textures, every module order)
#   build_render_test.sh  the cache through the whole renderer (test_render.exe: module DLLs built from
#                    src/, real frames, pixels, golden_fmt.json)
#   build_pad_test.sh     PadHook.h with a stand-in xinput1_3.dll: patch, mask rules, heartbeat, modules
#   build_key_test.sh     KeyHook.h with a stand-in client's keyboard reads: patch, press rules, modules
# --self-test runs every fault variant of all five (UiHook, cache, renderer, pad hook, key hook).
#
# A consumer's own build_test.sh calls this with NUI_TEST_OUT=<its out dir> and then runs its tests.
# NUI_GXX / NUI_FFXI_COPY / NUI_DLL override the compiler and the client DLL's source. That must be a
# copy of FFXiMain.dll exactly as shipped, outside the install: the tests load it, and its own start-up
# code unpacks and relocates its .text (section POL1). A memory dump of the unpacked image does not work.
# On Linux the Windows programs run under Wine: host.sh, and README.md "On Linux".
set -e
cd "$(dirname "$0")"
. ./host.sh
GXX="${NUI_GXX:-i686-w64-mingw32-g++}"
PY="${NUI_PYTHON:-python}"
RUN="${NUI_RUN:-}"
OUT="${NUI_TEST_OUT:-${TEMP:-/tmp}/nui_test}"
FFXI_COPY="${NUI_FFXI_COPY:?set NUI_FFXI_COPY to a copy of FFXiMain.dll as shipped, outside the install}"
mkdir -p "$OUT/ffxi"
cp "$FFXI_COPY" "$OUT/ffxi/FFXiMain.dll"
echo "== nui sync check"
if [ -n "$NUI_SKIP_SYNC" ]; then
    echo "skipped (NUI_SKIP_SYNC): canonical src changed and not yet released/synced to the consumers"
else
    "$PY" ../sync.py check ${NUI_DLL:+--dll "$NUI_DLL"}      # NUI_DLL=<a built DLL>: it must carry the canonical tree too
fi
echo "== frozen ABIs (UiHook 2 rev 1, NuiCache major 1, as released in nui 1.0.0)"
"$PY" frozen_check.py
[ "$1" = "--self-test" ] && "$PY" frozen_check.py --self-test
echo "== docs: every Lua call and layer command"
"$PY" docs_check.py ${1:+"$1"}
FLAGS="-std=c++17 -O2 -m32 -Wall -Wextra -static -static-libgcc -static-libstdc++"
# one <output> <args...>: a failed compile ends the run, and leaves no former output that looks built
one() {
    exe="$1"; shift
    rm -f "$exe"
    "$GXX" $FLAGS "$@" -o "$exe" || { echo "FAIL [build] ${exe##*/} did not build" >&2; exit 1; }
}
one "$OUT/hook_client.dll" -shared hook_client.cpp
one "$OUT/hook_test.exe" hook_test.cpp
one "$OUT/cr_testhost.dll" -shared testhost.cpp
one "$OUT/hook_matrix.exe" hook_matrix.cpp
echo "== cr_testhost keeps the FPU's precision (D3DCREATE_FPU_PRESERVE): a number above 2^24 survives the device"
LUA="${NUI_LUA:-/c/Program Files (x86)/Lua/5.1/lua.exe}"
$RUN "$LUA" -e "package.cpath = [[$(cygpath -m "$OUT")/?.dll;]] .. package.cpath local T = require('cr_testhost') assert(T.make_device()) T.fill(0) local a = tonumber('17293316') local s = tostring(a + 1) print('cr_testhost: 17293316 + 1 = ' .. s) if s ~= '17293317' then print('FAIL [fpu] cr_testhost: single-precision FPU') os.exit(1) end"
# frame_check <dir>: the cr_testhost.dll in <dir> refuses what is not the wrapper's address (a call there ends the process)
frame_check() {
    $RUN "$LUA" -e "package.cpath = [[$(cygpath -m "$1")/?.dll;]] .. package.cpath local T = require('cr_testhost') assert(T.make_device()) local n = 0 for _, s in pairs({'00000000', '', 'live', '0x', '12345678', '1000A740 ', T.device(), 5, false}) do local r, why = T.frame(s or nil) if r ~= nil or type(why) ~= 'string' then print('FAIL [frame] cr_testhost: frame(' .. tostring(s) .. ') was not refused') os.exit(1) end n = n + 1 end print('cr_testhost: ' .. n .. ' bad sites refused')"
}
echo "== cr_testhost refuses a site that is not the wrapper"
frame_check "$OUT"
FFXI_W="$(cygpath -w "$OUT/ffxi/FFXiMain.dll")"
LAYOUT_W="$(cygpath -w "$(pwd)/layout_uihook.txt")"

# build_mods <dir> [extra flags...]: the hook_mod.cpp variants hook_matrix loads
build_mods() {
    dir="$1"; shift
    mkdir -p "$dir"
    # this header; the extra flags (the faults) go to these alone, so what fails is this header
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="a"' hook_mod.cpp -o "$dir/mod_a3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="b"' hook_mod.cpp -o "$dir/mod_b3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="c"' hook_mod.cpp -o "$dir/mod_c3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="m"' -DHOOKMOD_ORDER=-10 hook_mod.cpp -o "$dir/mod_m3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="o"' -DHOOKMOD_ORDER=5 hook_mod.cpp -o "$dir/mod_o3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="p"' -DHOOKMOD_ORDER=5 hook_mod.cpp -o "$dir/mod_p3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="s"' -DUIHOOK_TEST_SIG_BLIND hook_mod.cpp -o "$dir/mod_s3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="d"' -DHOOKMOD_NO_DETACH hook_mod.cpp -o "$dir/mod_d3.dll" &
    "$GXX" $FLAGS -shared "$@" '-DHOOKMOD_NAME="r"' -DUIHOOK_REV=4 -DHOOKMOD_ORDER=2 hook_mod.cpp -o "$dir/mod_r4.dll" &
    # revision 1 as it shipped, and revision 2's rule
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="a"' -DHOOKMOD_REV1 -DHOOKMOD_ORDER=7 hook_mod.cpp -o "$dir/mod_a1.dll" &
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="b"' -DHOOKMOD_REV1 -DHOOKMOD_ORDER=-3 hook_mod.cpp -o "$dir/mod_b1.dll" &
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="c"' -DHOOKMOD_REV1 hook_mod.cpp -o "$dir/mod_c1.dll" &
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="s"' -DHOOKMOD_REV1 -DUIHOOK_TEST_SIG_BLIND hook_mod.cpp -o "$dir/mod_s1.dll" &
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="d"' -DHOOKMOD_REV1 -DHOOKMOD_NO_DETACH hook_mod.cpp -o "$dir/mod_d1.dll" &
    "$GXX" $FLAGS -shared '-DHOOKMOD_NAME="n"' -DHOOKMOD_RULE2 -DHOOKMOD_ORDER=-4 hook_mod.cpp -o "$dir/mod_n2.dll" &
    "$GXX" $FLAGS -shared -DHOOKMOD_ABI1 hook_mod.cpp -o "$dir/mod_x0.dll" &
    wait
    for m in a3 b3 c3 m3 o3 p3 s3 d3 r4 a1 b1 c1 s1 d1 n2 x0; do [ -f "$dir/mod_$m.dll" ] || { echo "FAIL [build] $dir/mod_$m.dll did not build"; exit 1; }; done
}
rm -rf "$OUT/mods"
build_mods "$OUT/mods"

echo "== hook_test"
$RUN "$OUT/hook_test.exe" "$FFXI_W" "$(cygpath -w "$OUT/hook_client.dll")"
echo "== hook_matrix"
$RUN "$OUT/hook_matrix.exe" "$FFXI_W" "$(cygpath -w "$OUT/mods")" "$LAYOUT_W"

if [ "$1" = "--self-test" ]; then
    echo "== hook self-test: every broken UiHook must be caught by its check"
    bad=0
    for pair in NO_HANDOVER:handover HANDOVER_FIRST:owner NO_REV_TAKEOVER:owner SKIP_FOREIGN:draw \
                LAYOUT_SWAP:layout NO_LIVENESS:liveness NO_ABI1_CHECK:abi1 SCAN_FIRST:join \
                NO_LOCK_BREAK:lock SPLIT_PATCH:patch NO_DRAIN:drain \
                ORDER_IGNORED:order ORDER_DESCENDING:order ORDER_TIES:ties ORDER_AT_REGISTER:live \
                ORDER_SUBTRACTS:extreme NO_RECHECK:midframe ORDER_ANY_SLOT:setorder \
                NO_IDENTITY:midframe; do
        fault="${pair%%:*}"; tag="${pair#*:}"
        dir="$OUT/fault_$fault"
        rm -rf "$dir"
        build_mods "$dir" "-DUIHOOK_FAULT_$fault"
        if $RUN "$OUT/hook_matrix.exe" "$FFXI_W" "$(cygpath -w "$dir")" "$LAYOUT_W" > "$dir/out.txt" 2>&1; then
            echo "NOT CAUGHT  UIHOOK_FAULT_$fault: hook_matrix passed"; bad=1
        elif grep -q "^FAIL \[$tag\]" "$dir/out.txt"; then
            echo "caught      UIHOOK_FAULT_$fault by [$tag]: $(grep -c '^FAIL ' "$dir/out.txt") FAIL lines, first: $(grep -m1 "^FAIL \[$tag\]" "$dir/out.txt" | cut -c1-150)"
        else
            echo "WRONG CHECK UIHOOK_FAULT_$fault: failed, but no FAIL [$tag]:"; grep -m3 '^FAIL' "$dir/out.txt"; bad=1
        fi
    done
    dir="$OUT/fault_FRAME_ANY_SITE"
    rm -rf "$dir"; mkdir -p "$dir"
    one "$dir/cr_testhost.dll" -shared -DNUI_FAULT_FRAME_ANY_SITE testhost.cpp
    if ! frame_check "$dir" > "$dir/out.txt" 2>&1 && grep -q '^FAIL \[frame\]' "$dir/out.txt"; then
        echo "caught      NUI_FAULT_FRAME_ANY_SITE by [frame]: $(grep -m1 '^FAIL \[frame\]' "$dir/out.txt")"
    else echo "NOT CAUGHT  NUI_FAULT_FRAME_ANY_SITE by [frame] (log $dir/out.txt)"; bad=1; fi
    [ $bad = 0 ] && echo "hook self-test: all 20 faults caught" || { echo "hook self-test: FAILED"; exit 1; }
fi

echo "== cache (build_cache_test.sh)"
NUI_GXX="$GXX" NUI_TEST_OUT="$OUT" sh ./build_cache_test.sh ${1:+"$1"}
echo "== renderer + cache (build_render_test.sh)"
NUI_GXX="$GXX" NUI_TEST_OUT="$OUT" NUI_FFXI_COPY="$OUT/ffxi/FFXiMain.dll" sh ./build_render_test.sh ${1:+"$1"}
echo "== layer build path (build_build_test.sh)"
NUI_GXX="$GXX" NUI_TEST_OUT="$OUT" NUI_FFXI_COPY="$OUT/ffxi/FFXiMain.dll" sh ./build_build_test.sh ${1:+"$1"}
echo "== pad hook (build_pad_test.sh)"
NUI_GXX="$GXX" NUI_TEST_OUT="$OUT" sh ./build_pad_test.sh ${1:+"$1"}
echo "== key hook (build_key_test.sh)"
NUI_GXX="$GXX" NUI_TEST_OUT="$OUT" sh ./build_key_test.sh ${1:+"$1"}
echo "nui library tests: all pass"
