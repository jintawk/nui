# host.sh - what differs between Windows (an MSYS shell) and Linux with Wine. Every build_*.sh reads it after its cd.
# Under MSYS, which has cygpath, only AR is set here and nothing else changes. Elsewhere:
#   cygpath       a stand-in for the two forms the scripts use: a Linux path to Wine's Z: drive. Programs under Wine get
#                 converted paths; the compiler, python and the shell keep Linux paths.
#   NUI_RUN       what starts a Windows program: wine unless set. Set and empty: the exe itself (binfmt_misc).
#   NUI_FFXI_DIR  may be a Linux path; made the Windows path with a trailing backslash that the tests want.
#   LC_ALL        C.UTF-8 when the locale is not UTF-8: Wine cannot make a file name outside ASCII without it.
#   AR            the cross compiler's own ar: another system's ar may not index Windows objects.
AR=ar
if ! command -v cygpath > /dev/null 2>&1; then
    cygpath() {   # cygpath -w|-m <path>
        case "$2" in
            [A-Za-z]:*) _p="$2" ;;
            /*) _p="Z:$2" ;;
            *) _p="Z:$PWD/$2" ;;
        esac
        case "$1" in
            -w) printf '%s\n' "$_p" | tr / '\\' ;;
            -m) printf '%s\n' "$_p" | tr '\\' / ;;
            *) echo "host.sh: cygpath $1 is not supported" >&2; return 1 ;;
        esac
    }
    NUI_RUN="${NUI_RUN-wine}"
    case "$NUI_FFXI_DIR" in /*) NUI_FFXI_DIR="$(cygpath -w "${NUI_FFXI_DIR%/}")\\" ;; esac
    case "${LC_ALL:-${LC_CTYPE:-$LANG}}" in *[Uu][Tt][Ff]-8|*[Uu][Tt][Ff]8) ;; *) export LC_ALL=C.UTF-8 ;; esac
    _ar="${NUI_GXX:-i686-w64-mingw32-g++}"; _ar="${_ar%g++}ar"
    if command -v "$_ar" > /dev/null 2>&1; then AR="$_ar"; fi
fi

# find_dgvoodoo: DGV = the dgVoodoo D3D8.dll to compare on, or empty with the reason in DGV_SKIP. NUI_DGVOODOO=<path>
# is taken as it is, and empty means skip. The default is the D3D8.dll beside the PlayOnline viewer, and only when its
# version resource (UTF-16, so without the zero bytes) names the product dgVoodoo: other wrappers use that place too.
find_dgvoodoo() {
    DGV="${NUI_DGVOODOO-/c/Program Files (x86)/PlayOnline/SquareEnix/PlayOnlineViewer/D3D8.dll}"
    DGV_SKIP=
    if [ -z "$DGV" ]; then DGV_SKIP="NUI_DGVOODOO is empty"
    elif [ ! -f "$DGV" ]; then DGV_SKIP="no file $DGV"
    elif [ -z "${NUI_DGVOODOO+set}" ] && ! tr -d '\000' < "$DGV" | LC_ALL=C grep -aq 'ProductNamedgVoodoo'; then
        DGV_SKIP="$DGV is not dgVoodoo"
    fi
    if [ -n "$DGV_SKIP" ]; then DGV=; fi
}
