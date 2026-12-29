// font_spike.cpp - what GDI gives for a page of system-font glyphs (the question behind src/font.cpp): run it
// on Windows and under Wine and compare the two printouts. Standalone, uses nothing of the library.
//
//   i686-w64-mingw32-g++ -std=c++17 -O2 -m32 -Wall -Wextra font_spike.cpp -o font_spike.exe -static -lgdi32 -luser32
//   font_spike.exe <nuitest.ttf> <picture folder> [family=regular.ttf[;bold.ttf[;...]]]...
//
// A family without "=" is taken as installed. Files are loaded for this process only (FR_PRIVATE) and removed
// again. Parts:
//   test     every texel of nuitest.ttf (make_test_font.py) at 16, 32 and 48 px against its rectangles, with
//            GetGlyphOutline(GGO_GRAY8_BITMAP): boxes, advances, values 0 and 64 only. exit code 1 if not
//   real     each family at 12 to 48 px: grey levels, how GGO_METRICS and GGO_GRAY8_BITMAP boxes differ, how the
//            advances differ from the text calls', and pictures of a sentence by GetGlyphOutline and by TextOut
//   names    what GDI says when a name is not installed: GetTextFace and the font's own name table
//   bold     weight 700 with and without a bold file
//   times    199 metrics, 199 bitmaps, first and later calls, and the address space a face takes
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "png_write.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

MAT2 const kIdent {{0, 1}, {0, 0}, {0, 0}, {0, 1}};

double now_us() {
    static LARGE_INTEGER f {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1e6 / double(f.QuadPart);
}

std::vector<unsigned> charset() {
    std::vector<unsigned> c;
    for (unsigned u = 0x21; u <= 0x7E; ++u) c.push_back(u);
    for (unsigned u = 0xA1; u <= 0xFF; ++u) c.push_back(u);
    for (unsigned u : {0x2013u, 0x2014u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2026u, 0x20ACu, 0x2122u}) c.push_back(u);
    return c;
}

std::wstring wide(std::string const& s) {
    std::wstring w(s.size() + 1, L'\0');
    w.resize(std::size_t((std::max)(1, MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], int(w.size())))) - 1);
    return w;
}
std::string narrow(std::wstring const& w) {
    std::string s(w.size() * 3 + 1, '\0');
    s.resize(std::size_t((std::max)(1, WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], int(s.size()), nullptr, nullptr))) - 1);
    return s;
}

struct Face {
    HDC dc = nullptr;
    HFONT f = nullptr;
    HGDIOBJ old = nullptr;
    Face(std::wstring const& name, int px, int weight, DWORD quality = ANTIALIASED_QUALITY) {
        dc = CreateCompatibleDC(nullptr);
        f = CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, quality,
                        DEFAULT_PITCH | FF_DONTCARE, name.c_str());
        old = SelectObject(dc, f);
    }
    ~Face() { SelectObject(dc, old); DeleteObject(f); DeleteDC(dc); }
    Face(Face const&) = delete;
    Face& operator=(Face const&) = delete;
};

struct Glyph { GLYPHMETRICS m {}; DWORD size = 0; std::vector<unsigned char> g; int stride() const { return (int(m.gmBlackBoxX) + 3) & ~3; } };

bool outline(HDC dc, unsigned c, Glyph& o) {
    o.size = GetGlyphOutlineW(dc, c, GGO_GRAY8_BITMAP, &o.m, 0, nullptr, &kIdent);
    if (o.size == GDI_ERROR) return false;
    o.g.assign(o.size, 0);
    return !o.size || GetGlyphOutlineW(dc, c, GGO_GRAY8_BITMAP, &o.m, o.size, o.g.data(), &kIdent) != GDI_ERROR;
}

std::string text_face(HDC dc) {
    wchar_t b[64] {};
    GetTextFaceW(dc, 64, b);
    return narrow(b);
}

unsigned be(unsigned char const* p, int n) { unsigned v = 0; while (n--) v = v << 8 | *p++; return v; }

// the family (id 1) and full name (id 4) records for Windows from the font's own name table
std::string table_names(HDC dc) {
    DWORD const tag = 'n' | 'a' << 8 | 'm' << 16 | DWORD('e') << 24;
    DWORD const n = GetFontData(dc, tag, 0, nullptr, 0);
    if (n == GDI_ERROR || n < 6) return "(no name table)";
    std::vector<unsigned char> d(n);
    GetFontData(dc, tag, 0, d.data(), n);
    std::string out;
    unsigned const cnt = be(&d[2], 2), base = be(&d[4], 2);
    for (unsigned i = 0; i < cnt && 6 + 12 * (i + 1) <= n; ++i) {
        unsigned char const* r = &d[6 + 12 * i];
        unsigned const len = be(r + 8, 2), at = base + be(r + 10, 2), id = be(r + 6, 2);
        if (be(r, 2) != 3 || (id != 1 && id != 4) || be(r + 4, 2) != 0x409 || at + len > n) continue;
        std::wstring w;
        for (unsigned k = 0; k + 1 < len; k += 2) w += wchar_t(be(&d[at + k], 2));
        out += (out.empty() ? "" : " / ") + narrow(w);
    }
    return out.empty() ? "(no English record)" : out;
}

int g_fail = 0;
void fail(char const* fmt, unsigned c, int px, int a, int b) {
    if (++g_fail <= 20) { std::printf("  FAIL U+%04X %d px: ", c, px); std::printf(fmt, a, b); std::printf("\n"); }
}

// ---- test ------------------------------------------------------------------------------------------------
void test_font() {
    std::vector<unsigned> const cs = charset();
    for (int px : {16, 32, 48}) {
        int const k = px / 16;
        Face f(L"nui test", px, 400);
        TEXTMETRICW tm {};
        GetTextMetricsW(f.dc, &tm);
        long texels = 0, full = 0, other = 0;
        for (int i = 0; i < int(cs.size()); ++i) {
            if (cs[i] == 0x2122) continue;
            Glyph g;
            if (!outline(f.dc, cs[i], g)) { fail("GetGlyphOutline failed (%d %d)", cs[i], px, 0, 0); continue; }
            int const x0 = i % 3 - 1, w = 4 + i % 5, top = 10 + i % 3, bot = -(i % 4), adv = x0 + w + 1 + i % 2;
            if (int(g.m.gmBlackBoxX) != w * k || int(g.m.gmBlackBoxY) != (top - bot) * k) {
                fail("box %d x %d", cs[i], px, int(g.m.gmBlackBoxX), int(g.m.gmBlackBoxY));
                continue;
            }
            if (g.m.gmptGlyphOrigin.x != x0 * k || g.m.gmptGlyphOrigin.y != top * k) fail("origin %d %d", cs[i], px, g.m.gmptGlyphOrigin.x, g.m.gmptGlyphOrigin.y);
            if (g.m.gmCellIncX != adv * k) fail("advance %d, want %d", cs[i], px, g.m.gmCellIncX, adv * k);
            for (int y = 0; y < (top - bot) * k; ++y)
                for (int x = 0; x < w * k; ++x) {
                    int const gx = x / k, gy = top - 1 - y / k;          // the grid cell this texel is in
                    int const bit = gy - bot - 2;
                    bool const ink = gx == 0 || gy == bot || (gx >= 2 && bit >= 0 && bit < 8 && (i >> bit & 1));
                    int const v = g.g[std::size_t(y) * g.stride() + x];
                    ++texels;
                    if (v == 64) ++full;
                    if (v != 0 && v != 64) ++other;
                    if (v != (ink ? 64 : 0)) fail("texel is %d, want %d", cs[i], px, v, ink ? 64 : 0);
                }
        }
        Glyph sp;
        outline(f.dc, ' ', sp);
        std::printf("  %2d px: %ld texels, %ld full, %ld neither 0 nor 64; ascent %ld descent %ld; space: size %lu, box %u x %u, advance %d\n",
                    px, texels, full, other, tm.tmAscent, tm.tmDescent, sp.size, sp.m.gmBlackBoxX, sp.m.gmBlackBoxY, sp.m.gmCellIncX);
    }
    std::printf("  test font: %s (%d failures)\n", g_fail ? "NOT EXACT" : "exact", g_fail);
}

// ---- pictures ----------------------------------------------------------------------------------------------
wchar_t const kText[] = L"The quick brown fox jumps over 1,234 lazy dogs. Level 75 (Rare/Ex) \x2013 \x201CMi\x2019ll\x201D \x20AC 50%";
constexpr int kPicW = 760;

struct Pic {
    int h;
    std::vector<unsigned char> cov;                 // coverage 0-255
    explicit Pic(int height) : h(height), cov(std::size_t(kPicW) * height) {}
};

// light text on dark blue, then dark on light, one over the other; `zoom` whole-pixel enlargement
void save_pic(std::string const& path, std::vector<Pic> const& rows, int zoom, int crop_w) {
    int total = 0;
    for (Pic const& p : rows) total += p.h;
    std::vector<unsigned char> all;
    for (Pic const& p : rows) all.insert(all.end(), p.cov.begin(), p.cov.end());
    auto px = [&](int x, int y) {
        x /= zoom; y /= zoom;
        bool const dark = y >= total;
        int const a = all[std::size_t(dark ? y - total : y) * kPicW + x];
        int const fg = dark ? 24 : 240, bg[3] = {dark ? 232 : 24, dark ? 228 : 30, dark ? 214 : 64};
        std::uint32_t c = 0;
        for (int b : bg) c = c << 8 | std::uint32_t((fg * a + b * (255 - a) + 127) / 255);
        return c;
    };
    pngw::save(path, pngw::encode(crop_w * zoom, total * 2 * zoom, 3, px));
}

Pic by_outline(std::wstring const& fam, int px, int weight) {
    Face f(fam, px, weight);
    TEXTMETRICW tm {};
    GetTextMetricsW(f.dc, &tm);
    Pic p(int(tm.tmHeight) + 6);
    int pen = 4;
    for (wchar_t const* c = kText; *c; ++c) {
        Glyph g;
        if (!outline(f.dc, *c, g)) continue;
        if (g.size)
            for (int y = 0; y < int(g.m.gmBlackBoxY); ++y)
                for (int x = 0; x < int(g.m.gmBlackBoxX); ++x) {
                    int const X = pen + g.m.gmptGlyphOrigin.x + x, Y = 3 + tm.tmAscent - g.m.gmptGlyphOrigin.y + y;
                    if (X < 0 || Y < 0 || X >= kPicW || Y >= p.h) continue;
                    unsigned char& d = p.cov[std::size_t(Y) * kPicW + X];
                    d = (unsigned char)(std::max)(int(d), (std::min)(255, g.g[std::size_t(y) * g.stride() + x] * 255 / 64));
                }
        pen += g.m.gmCellIncX;
    }
    return p;
}

Pic by_textout(std::wstring const& fam, int px, int weight) {
    Face f(fam, px, weight);
    TEXTMETRICW tm {};
    GetTextMetricsW(f.dc, &tm);
    Pic p(int(tm.tmHeight) + 6);
    BITMAPINFO bi {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = kPicW;
    bi.bmiHeader.biHeight = -p.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(f.dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(f.dc, bmp);
    std::memset(bits, 0, std::size_t(kPicW) * p.h * 4);
    SetBkMode(f.dc, TRANSPARENT);
    SetTextColor(f.dc, RGB(255, 255, 255));
    TextOutW(f.dc, 4, 3, kText, int(wcslen(kText)));
    GdiFlush();
    for (std::size_t i = 0; i < p.cov.size(); ++i) p.cov[i] = (unsigned char)(static_cast<std::uint32_t*>(bits)[i] >> 8);
    SelectObject(f.dc, old);
    DeleteObject(bmp);
    return p;
}

int grey_levels(Pic const& p) {
    bool seen[256] {};
    for (unsigned char c : p.cov) seen[c] = true;
    return int(std::count(seen + 1, seen + 255, true));
}

std::string file_name(std::wstring const& fam) {
    std::string s = narrow(fam);
    for (char& c : s) if (c == ' ') c = '_';
    return s;
}

// ---- real --------------------------------------------------------------------------------------------------
void real(std::wstring const& fam, std::string const& out) {
    std::vector<unsigned> const cs = charset();
    std::printf("  %s\n    px  levels(GGO) partial%%  levels(TextOut)  boxes: GGO_METRICS != GRAY8  advance != GetCharWidth32  sum != extent  kerned?\n",
                narrow(fam).c_str());
    for (int px : {12, 13, 14, 15, 16, 17, 18, 20, 24, 32, 48}) {
        Face f(fam, px, 400);
        bool seen[256] {};
        long ink = 0, part = 0;
        int boxes = 0, adv = 0, sum = 0;
        std::wstring all;
        for (unsigned c : cs) {
            Glyph g;
            if (!outline(f.dc, c, g)) { std::printf("    U+%04X failed\n", c); continue; }
            for (unsigned char v : g.g) { seen[v] = true; if (v) ++ink; if (v && v < 64) ++part; }
            GLYPHMETRICS m {};
            GetGlyphOutlineW(f.dc, c, GGO_METRICS, &m, 0, nullptr, &kIdent);
            if (std::memcmp(&m, &g.m, sizeof m) != 0) ++boxes;
            INT w = 0;
            GetCharWidth32W(f.dc, c, c, &w);
            if (w != g.m.gmCellIncX) ++adv;
            sum += g.m.gmCellIncX;
            all += wchar_t(c);
        }
        SIZE ext {};
        GetTextExtentPoint32W(f.dc, all.c_str(), int(all.size()), &ext);
        std::printf("    %2d  %11ld  %7.0f  %15d  %27d  %27d  %6d/%ld\n", px, long(std::count(seen + 1, seen + 64, true)),
                    ink ? 100.0 * part / ink : 0.0, grey_levels(by_textout(fam, px, 400)), boxes, adv, sum, long(ext.cx));
    }
    for (int px : {12, 14, 16, 24}) {
        std::vector<Pic> rows;
        rows.push_back(by_outline(fam, px, 400));
        rows.push_back(by_textout(fam, px, 400));
        std::string const b = out + file_name(fam) + "_" + std::to_string(px);
        save_pic(b + ".png", rows, 1, kPicW);
        save_pic(b + "_x4.png", rows, 4, 250);
    }
}

// ---- names, bold -----------------------------------------------------------------------------------------------
void names(std::vector<std::wstring> ask) {
    for (std::wstring const& n : ask) {
        Face f(n, 16, 400);
        TEXTMETRICW tm {};
        GetTextMetricsW(f.dc, &tm);
        unsigned char head[54] {};
        DWORD const h = GetFontData(f.dc, 'h' | 'e' << 8 | 'a' << 16 | DWORD('d') << 24, 0, head, 54);
        std::printf("  asked '%s': GetTextFace '%s', name table '%s', outline %d, head %ld bytes, magic %08X, checksum adjustment %08X\n",
                    narrow(n).c_str(), text_face(f.dc).c_str(), table_names(f.dc).c_str(), GetOutlineTextMetricsW(f.dc, 0, nullptr) != 0,
                    long(h), be(head + 12, 4), be(head + 8, 4));
    }
}

void bold(std::wstring const& fam, std::string const& out) {
    long ink[2] {}, adv[2] {}, tmw[2] {};
    std::vector<Pic> rows;
    for (int b = 0; b < 2; ++b) {
        Face f(fam, 16, b ? 700 : 400);
        TEXTMETRICW tm {};
        GetTextMetricsW(f.dc, &tm);
        tmw[b] = tm.tmWeight;
        for (unsigned c : charset()) {
            Glyph g;
            if (!outline(f.dc, c, g)) continue;
            for (unsigned char v : g.g) ink[b] += v;
            adv[b] += g.m.gmCellIncX;
        }
        rows.push_back(by_outline(fam, 16, b ? 700 : 400));
        if (b) std::printf("  %s: name table at 700 '%s'; tmWeight %ld -> %ld, ink %ld -> %ld (%+.0f%%), advances %ld -> %ld\n", narrow(fam).c_str(),
                           table_names(f.dc).c_str(), tmw[0], tmw[1], ink[0] / 64, ink[1] / 64, 100.0 * (ink[1] - ink[0]) / ink[0], adv[0], adv[1]);
    }
    save_pic(out + file_name(fam) + "_bold_x3.png", rows, 3, 330);
}

// ---- times, memory --------------------------------------------------------------------------------------------
std::size_t address_space() {
    std::size_t used = 0;
    MEMORY_BASIC_INFORMATION mi;
    for (char* p = nullptr; VirtualQuery(p, &mi, sizeof mi); p = static_cast<char*>(mi.BaseAddress) + mi.RegionSize) {
        if (mi.State != MEM_FREE) used += mi.RegionSize;
        if (reinterpret_cast<std::uintptr_t>(mi.BaseAddress) + mi.RegionSize < reinterpret_cast<std::uintptr_t>(mi.BaseAddress)) break;
    }
    return used;
}

struct Part { std::wstring fam; int px; double us; bool raster; };
void run_part(Part& p) {
    double const t0 = now_us();
    Face f(p.fam, p.px, 400);
    TEXTMETRICW tm {};
    GetTextMetricsW(f.dc, &tm);
    std::vector<unsigned char> b;
    for (unsigned c : charset()) {
        GLYPHMETRICS m {};
        DWORD const n = GetGlyphOutlineW(f.dc, c, GGO_GRAY8_BITMAP, &m, 0, nullptr, &kIdent);
        if (!p.raster || n == GDI_ERROR || !n) continue;
        b.resize(n);
        GetGlyphOutlineW(f.dc, c, GGO_GRAY8_BITMAP, &m, n, b.data(), &kIdent);
    }
    p.us = now_us() - t0;
}
DWORD WINAPI part_thread(void* p) { run_part(*static_cast<Part*>(p)); return 0; }

void times(std::wstring const& fam) {
    std::size_t const m0 = address_space();
    std::printf("  %-18s", narrow(fam).c_str());
    for (int px : {14, 24, 48}) {
        Part first {fam, px, 0, false};
        run_part(first);
        std::vector<double> met, ras;
        for (int i = 0; i < 9; ++i) {
            Part a {fam, px, 0, false}, b {fam, px, 0, true};
            run_part(a);
            HANDLE const th = CreateThread(nullptr, 0, part_thread, &b, 0, nullptr);      // as the decode thread would
            WaitForSingleObject(th, INFINITE);
            CloseHandle(th);
            met.push_back(a.us);
            ras.push_back(b.us);
        }
        std::sort(met.begin(), met.end());
        std::sort(ras.begin(), ras.end());
        std::printf(" | %2d px: metrics first %5.2f, median %5.2f; raster median %5.2f, max %5.2f ms", px, first.us / 1000, met[4] / 1000, ras[4] / 1000, ras[8] / 1000);
    }
    std::printf(" | address space +%.1f MB\n", double(address_space() - m0) / 1048576);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: font_spike <nuitest.ttf> <picture folder> [family[=file;file]]...\n"); return 2; }
    std::string out = argv[2];
    if (out.back() != '\\') out += '\\';
    std::vector<std::wstring> files {wide(argv[1])}, fams;
    for (int i = 3; i < argc; ++i) {
        std::string a = argv[i];
        std::size_t e = a.find('=');
        fams.push_back(wide(a.substr(0, e)));
        while (e != std::string::npos) {
            std::size_t const n = a.find(';', e + 1);
            files.push_back(wide(a.substr(e + 1, n == std::string::npos ? n : n - e - 1)));
            e = n;
        }
    }
    std::printf("== names before any file is loaded\n");
    names({L"nui test"});
    for (std::wstring const& f : files) {
        int const n = AddFontResourceExW(f.c_str(), FR_PRIVATE, nullptr);
        std::printf("  loaded %s: %d face(s)\n", narrow(f).c_str(), n);
        if (!n) return 1;
    }
    std::printf("== times (before anything else touches the faces; 199 glyphs)\n");
    times(L"nui test");
    for (std::wstring const& f : fams) times(f);
    std::printf("== test font\n");
    test_font();
    std::printf("== real fonts\n");
    for (std::wstring const& f : fams) real(f, out);
    std::printf("== names\n");
    std::vector<std::wstring> ask {L"nui test", L"NUI TEST", L"nui test missing", L"", L"MS Shell Dlg", L"Helv", L"Helvetica", L"Tahoma", L"Arial", L"Fixedsys", L"Marlett"};
    ask.insert(ask.end(), fams.begin(), fams.end());
    names(ask);
    std::printf("== bold\n");
    bold(L"nui test", out);
    for (std::wstring const& f : fams) bold(f, out);
    std::printf("== GDI objects at the end: %lu (Wine always says 0)\n", GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS));
    for (std::wstring const& f : files) RemoveFontResourceExW(f.c_str(), FR_PRIVATE, nullptr);
    return g_fail ? 1 : 0;
}
