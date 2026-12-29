// font_checks.hpp - the checks of src/font.cpp, part of test_build.cpp (check mode, before the records; it uses
// that file's fail() and Rng). Tags, each with NUI_FAULT_FONT_* variants in build_build_test.sh:
//   futf    UTF-8 decoding, whole and broken, and the page's character set
//   fpack   the page layout: gutters, no overlap, the first size that fits, too large
//   fkey    the cache key: name, weight, px and every byte of 'head' change it, the name's case does not
//   fpage   the test font's metrics and page, texel for texel; grey levels between; a font swapped meanwhile
//   fname   which names open a font: its own, a long one whole or cut; not one GDI answers with another font, an alias
//           of another one, or a font without outlines; the same answer from font_have; a forged name table
//   fops    the F command: fields, limits, the reserved size, what draws nothing
//   fgdi    gdi32 bound by the first use only; no object left or used on another thread, whatever fails or throws
// The fonts are fixtures/nuitest.ttf, nuilong.ttf and nuistyle.ttf (make_test_font.py has the rule their glyphs follow
// and their names), loaded for this process only. The GDI calls go through counting stand-ins, because a process's
// object count is not kept on Wine.
#pragma once
#include "face.hpp"

#include <new>

// Every C++ allocation of this program: one chosen allocation of one thread can be made to fail. Not inlined, or
// GCC warns of a mismatch between the pair.
#define FONT_CHECKS_NOINLINE __attribute__((noinline))
static volatile LONG g_new_countdown = 0;             // 1 = the next one fails; 0 = none
static volatile DWORD g_new_thread = 0;
static volatile LONG g_new_bytes = 0;                  // asked for by all of them
FONT_CHECKS_NOINLINE void* operator new(std::size_t n) {
    if (g_new_countdown > 0 && GetCurrentThreadId() == g_new_thread && InterlockedDecrement(&g_new_countdown) == 0) throw std::bad_alloc();
    InterlockedExchangeAdd(&g_new_bytes, LONG(n));
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
FONT_CHECKS_NOINLINE void operator delete(void* p) noexcept { std::free(p); }
FONT_CHECKS_NOINLINE void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace font_checks {

// ---- stand-ins for the GDI functions --------------------------------------------------------------------------
FontGdi g_real;
CRITICAL_SECTION g_cs;
struct Obj { bool font; DWORD thread; HGDIOBJ selected; };
std::map<void*, Obj> g_objs;                          // live contexts and fonts
long g_made = 0, g_wrong_thread = 0, g_bad_delete = 0;
int g_fail_call = 0, g_calls = 0;                     // the nth call fails (0 = none)
int g_flip_head = -1;                                 // 'head' read with this byte changed
bool g_grow_box = false, g_bitmap_font = false, g_alias = false;
std::wstring g_asked;
std::vector<unsigned char> g_names;                   // not empty: every font's 'name' table

struct Cs {                                           // the stand-ins' own allocations do not count
    DWORD const t;
    Cs() : t((EnterCriticalSection(&g_cs), g_new_thread)) { g_new_thread = 0; }
    ~Cs() { g_new_thread = t; LeaveCriticalSection(&g_cs); }
};
bool call_fails() {
    Cs l;
    return ++g_calls == g_fail_call;
}
void used(void* o) {
    Cs l;
    auto it = g_objs.find(o);
    if (it == g_objs.end() || it->second.thread != GetCurrentThreadId()) ++g_wrong_thread;
}
HDC WINAPI t_create_dc(HDC h) {
    if (call_fails()) return nullptr;
    HDC const dc = g_real.create_dc(h);
    Cs l;
    g_objs[dc] = {false, GetCurrentThreadId(), nullptr};
    ++g_made;
    return dc;
}
BOOL WINAPI t_delete_dc(HDC dc) {
    used(dc);
    Cs l;
    g_objs.erase(dc);
    return g_real.delete_dc(dc);
}
HFONT WINAPI t_create_font(int h, int w, int e, int o, int wt, DWORD i, DWORD u, DWORD s, DWORD cs, DWORD op, DWORD cp, DWORD q, DWORD pf, LPCWSTR name) {
    if (call_fails()) return nullptr;
    HFONT const f = g_real.create_font(h, w, e, o, wt, i, u, s, cs, op, cp, q, pf, name);
    Cs l;
    g_asked = name;
    g_objs[f] = {true, GetCurrentThreadId(), nullptr};
    ++g_made;
    return f;
}
HGDIOBJ WINAPI t_select(HDC dc, HGDIOBJ o) {
    used(dc);
    bool ours;
    {
        Cs l;
        ours = g_objs.count(o) != 0;
    }
    if (ours && call_fails()) return nullptr;          // putting the old font back never fails
    Cs l;
    g_objs[dc].selected = o;
    return g_real.select(dc, o);
}
BOOL WINAPI t_delete_object(HGDIOBJ o) {
    used(o);
    Cs l;
    for (auto const& e : g_objs) if (!e.second.font && e.second.selected == o) ++g_bad_delete;     // still selected
    g_objs.erase(o);
    return g_real.delete_object(o);
}
int WINAPI t_text_face(HDC dc, int n, LPWSTR b) {
    if (!g_alias) return g_real.text_face(dc, n, b);
    lstrcpynW(b, g_asked.c_str(), n);                  // as GDI does for a name the registry maps to another font
    return lstrlenW(b) + 1;
}
BOOL WINAPI t_text_metrics(HDC dc, LPTEXTMETRICW t) { return call_fails() ? FALSE : g_real.text_metrics(dc, t); }
DWORD WINAPI t_font_data(HDC dc, DWORD tag, DWORD at, PVOID b, DWORD n) {
    if (g_bitmap_font || call_fails()) return GDI_ERROR;
    used(dc);
    if (!g_names.empty() && tag == 0x656D616E) {       // 'name'
        if (!b) return DWORD(g_names.size());
        DWORD const k = (std::min)(n, DWORD(g_names.size()));
        std::memcpy(b, g_names.data(), k);
        return k;
    }
    DWORD const r = g_real.font_data(dc, tag, at, b, n);
    if (g_flip_head >= 0 && b && n == 54) static_cast<unsigned char*>(b)[g_flip_head] ^= 1;
    return r;
}
DWORD WINAPI t_glyph_indices(HDC dc, LPCWSTR s, int n, LPWORD o, DWORD fl) { return call_fails() ? GDI_ERROR : g_real.glyph_indices(dc, s, n, o, fl); }
DWORD WINAPI t_glyph_outline(HDC dc, UINT c, UINT f, LPGLYPHMETRICS m, DWORD n, LPVOID b, MAT2 const* t) {
    if (call_fails()) return GDI_ERROR;
    DWORD const r = g_real.glyph_outline(dc, c, f, m, n, b, t);
    if (g_grow_box && !b && r && r != GDI_ERROR) ++m->gmBlackBoxY;
    return r;
}

std::size_t live() { Cs l; return g_objs.size(); }

// ---- the test font's rule (make_test_font.py) ------------------------------------------------------------------
struct Shape {
    int i, x0, w, top, bottom, adv;
    explicit Shape(int slot) : i(slot), x0(i % 3 - 1), w(4 + i % 5), top(10 + i % 3), bottom(-(i % 4)), adv(x0 + w + 1 + i % 2) {}
    bool ink(int x, int row) const {                   // x from the box's left, row from its top, in 1/16 em
        int const y = top - 1 - row, bit = y - bottom - 2;
        return x == 0 || y == bottom || (x >= 2 && bit >= 0 && bit < 8 && (i >> bit & 1));
    }
};
constexpr int kMissing = kFontInked - 1;              // U+2122 is left out of the font

std::string encode(std::uint32_t c) {
    std::string s;
    if (c < 0x80) return std::string(1, char(c));
    int const more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    s += char((0xFF00 >> (more + 1) & 0xFF) | c >> 6 * more);
    for (int k = more - 1; k >= 0; --k) s += char(0x80 | (c >> 6 * k & 0x3F));
    return s;
}

void utf_checks() {
    struct { char const* in; std::vector<std::uint32_t> want; } const cases[] = {
        {"Az~", {'A', 'z', '~'}},
        {"\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", {0xE9, 0x20AC, 0x1F600}},
        {"\x80\xBF""a", {0xFFFD, 0xFFFD, 'a'}},                     // stray continuation bytes
        {"\xC3", {0xFFFD}},                                         // cut short at the end
        {"\xE2\x82", {0xFFFD}},
        {"\xE2\x82""a", {0xFFFD, 'a'}},                             // cut short by the next character
        {"\xE2\xC3\xA9", {0xFFFD, 0xE9}},
        {"\xC0\xAF", {0xFFFD, 0xFFFD}},                             // overlong
        {"\xE0\x80\xAF", {0xFFFD, 0xFFFD, 0xFFFD}},
        {"\xF0\x80\x80\xAF", {0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD}},
        {"\xED\xA0\x80", {0xFFFD, 0xFFFD, 0xFFFD}},                 // a surrogate
        {"\xF4\x90\x80\x80", {0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD}},     // above U+10FFFF
        {"\xF8\xFF", {0xFFFD, 0xFFFD}},
    };
    int k = 0;
    for (auto const& c : cases) {
        std::vector<std::uint32_t> got;
        for (char const *p = c.in, *e = p + std::strlen(p); p < e;) got.push_back(utf8_next(p, e));
        if (got != c.want) fail("futf", "case " + std::to_string(k) + " decodes to " + std::to_string(got.size()) + " characters, or other ones");
        ++k;
    }
    int bad = 0;
    for (std::uint32_t c = 0; c <= 0x10FFFF; ++c) {
        if (c >= 0xD800 && c < 0xE000) continue;
        std::string const s = encode(c);
        char const* p = s.data();
        if (utf8_next(p, s.data() + s.size()) != c || p != s.data() + s.size()) ++bad;
    }
    if (bad) fail("futf", std::to_string(bad) + " code points do not survive");
    Rng r(77);                                         // noise: what is accepted is exactly its own encoding
    for (int i = 0; i < 200000 && bad < 1; ++i) {
        char b[4];
        for (char& x : b) x = char(r.p(50) ? r.in(0x80, 0xFF) : r.in(0, 255));
        char const* p = b;
        std::uint32_t const c = utf8_next(p, b + 4);
        if (p <= b || p > b + 4) { fail("futf", "read outside the text"); break; }
        if (c != 0xFFFD && encode(c) != std::string(b, std::size_t(p - b))) { fail("futf", "accepted a form that is not U+" + std::to_string(c) + "'s own"); break; }
    }
    for (int i = 0; i <= kFontSpace; ++i)
        if (font_slot(font_char(i)) != i) { fail("futf", "slot " + std::to_string(i) + " does not come back"); break; }
    int in_set = 0;
    for (std::uint32_t c = 0; c <= 0x10FFFF; ++c) if (c != '?' && font_slot(c) != font_slot('?')) ++in_set;
    if (in_set != kFontInked - 1 + 2) fail("futf", std::to_string(in_set) + " characters are drawn as themselves, want 200");
}

void pack_checks() {
    struct { int n, w, h; } const edges[] = {{1, 256, 128}, {128, 256, 128}, {129, 256, 256}, {256, 256, 256}, {257, 512, 256}, {512, 512, 256},
        {513, 512, 512}, {1024, 512, 512}, {1025, 1024, 512}, {2048, 1024, 512}, {2049, 1024, 1024}, {4096, 1024, 1024}, {4097, 0, 0}};
    for (auto const& e : edges) {                      // cells of 16 x 16 with the gutter
        std::vector<FontGlyph> g(std::size_t(e.n));
        for (FontGlyph& q : g) q.w = q.h = 14;
        int w = 0, h = 0;
        bool const ok = font_pack(g.data(), e.n, w, h);
        if (ok != (e.w > 0) || w != e.w || h != e.h)
            fail("fpack", std::to_string(e.n) + " cells of 16 x 16 go to " + std::to_string(w) + " x " + std::to_string(h) + ", want " + std::to_string(e.w) + " x " + std::to_string(e.h));
    }
    Rng r(99);
    std::map<int, int> used_size;
    for (int t = 0; t < 400; ++t) {
        int const big = r.in(4, 90);
        std::vector<FontGlyph> g(kFontInked);
        for (FontGlyph& q : g)
            if (!r.p(5)) { q.w = std::uint16_t(r.in(1, big)); q.h = std::uint16_t(r.in(1, big)); }
        int w = 0, h = 0;
        if (!font_pack(g.data(), kFontInked, w, h)) { ++used_size[0]; continue; }
        ++used_size[w * h];
        std::vector<unsigned char> map(std::size_t(w) * h);
        for (FontGlyph const& q : g) {
            if (!q.w) continue;
            if (q.u < 1 || q.v < 1 || q.u + q.w + 1 > w || q.v + q.h + 1 > h) { fail("fpack", "a cell leaves the page"); return; }
            for (int y = q.v - 1; y < q.v + q.h + 1; ++y)
                for (int x = q.u - 1; x < q.u + q.w + 1; ++x)
                    if (map[std::size_t(y) * w + x]++) { fail("fpack", "two cells (box and gutter) overlap"); return; }
        }
    }
    std::printf("  fpack: 13 page edges, 400 random sets on %u page sizes\n", unsigned(used_size.size()));
}

bool same_key(NcKey const& a, NcKey const& b) { return a.kind == b.kind && a.fmt == b.fmt && a.a == b.a && a.b == b.b && a.hash == b.hash; }

void key_checks() {
    std::string err;
    FontPage p, q;
    if (!font_open("nui test", 16, 400, p, err)) { fail("fkey", err); return; }
    if (p.key.kind != 4 || p.key.fmt != kFmtFont || p.key.b != kFontSet) fail("fkey", "kind, fmt or character set");
    if (!font_open("NUI Test", 16, 400, q, err) || !same_key(p.key, q.key)) fail("fkey", "the name's case changes the key");
    if (!font_open("nui test", 17, 400, q, err) || same_key(p.key, q.key)) fail("fkey", "16 and 17 px share a key");
    if (!font_open("nui test", 16, 700, q, err) || same_key(p.key, q.key)) fail("fkey", "regular and bold share a key");
    g_flip_head = 9;                                   // another file under the same name: its checksum differs
    if (!font_open("nui test", 16, 400, q, err) || same_key(p.key, q.key)) fail("fkey", "two files under one name share a key");
    g_flip_head = -1;
    unsigned char head[54] {};
    std::uint64_t const h = font_hash(L"one", head, sizeof head);
    if (h == font_hash(L"two", head, sizeof head)) fail("fkey", "the name is not in the key");
    if (h != font_hash(L"ONE", head, sizeof head)) fail("fkey", "the hash minds the name's case");
    for (int i = 0; i < 54; ++i) {
        head[i] = 1;
        if (h == font_hash(L"one", head, sizeof head)) { fail("fkey", "byte " + std::to_string(i) + " of 'head' is not in the key"); break; }
        head[i] = 0;
    }
}

void page_checks() {
    std::string err;
    for (int px : {16, 32, 48}) {
        int const k = px / 16;
        std::string const at = std::to_string(px) + " px: ";
        FontPage p;
        std::vector<std::uint32_t> got;
        if (!font_open("nui test", px, 400, p, err) || !font_raster(p, got, err)) { fail("fpage", at + err); continue; }
        if (p.ascent != 13 * k || p.descent != 4 * k || p.height != 17 * k || p.cap != Shape('H' - 0x21).top * k || p.family != "nui test")
            fail("fpage", at + "ascent, descent, height, cap or name");
        std::vector<std::uint32_t> want(std::size_t(p.w) * p.h, 0x00FFFFFFu);
        bool ok = got.size() == want.size();
        for (int i = 0; i < kFontInked && ok; ++i) {
            FontGlyph const& g = p.glyph[i];
            Shape const s(i == kMissing ? '?' - 0x21 : i);          // a character the font lacks is a question mark
            if (g.w != s.w * k || g.h != (s.top - s.bottom) * k || g.left != s.x0 * k || g.top != s.top * k || g.adv != s.adv * k) {
                fail("fpage", at + "the metrics of slot " + std::to_string(i));
                ok = false;
                break;
            }
            for (int y = 0; y < g.h; ++y)
                for (int x = 0; x < g.w; ++x)
                    if (s.ink(x / k, y / k)) want[std::size_t(g.v + y) * p.w + g.u + x] = 0xFFFFFFFFu;
        }
        if (!ok) continue;
        long diff = 0;
        for (std::size_t i = 0; i < want.size(); ++i) diff += got[i] != want[i];
        if (diff) fail("fpage", at + std::to_string(diff) + " texels of the page are not what the font's rectangles give");
        FontGlyph const& sp = p.glyph[kFontSpace];
        if (sp.w || sp.adv != 4 * k) fail("fpage", at + "the space");
        std::string const text = "A \xC3\xA9\xE3\x81\x82";          // the last one is outside the set
        int const w = (Shape('A' - 0x21).adv + 4 + Shape(font_slot(0xE9)).adv + Shape('?' - 0x21).adv) * k;
        if (font_width(p, text.data(), text.size()) != w) fail("fpage", at + "font_width");
        std::printf("  fpage: %d px, page %d x %d, %u texels equal\n", px, p.w, p.h, unsigned(want.size() - std::size_t(diff)));
    }
    FontPage p;
    std::vector<std::uint32_t> px(3, 7);
    if (!font_open("nui test", 14, 400, p, err) || !font_raster(p, px, err)) { fail("fpage", err); return; }
    bool seen[256] {};
    for (std::uint32_t c : px) seen[c >> 24] = true;
    if (std::count(seen + 1, seen + 255, true) < 4) fail("fpage", "no grey levels at 14 px");
    std::vector<std::uint32_t> keep {1, 2, 3};
    g_flip_head = 9;
    if (font_raster(p, keep, err)) fail("fpage", "rastered another font than the page was laid out for");
    g_flip_head = -1;
    g_grow_box = true;
    if (font_raster(p, keep, err)) fail("fpage", "rastered a glyph whose box has changed");
    g_grow_box = false;
    if (keep.size() != 3) fail("fpage", "a failed raster touched the caller's pixels");
}

void name_checks() {
    std::string err;
    FontPage p;
    auto refused = [&](char const* what, std::string const& name, int px, int weight, char const* says) {
        err.clear();
        if (font_open(name, px, weight, p, err)) fail("fname", std::string(what) + ": accepted");
        else if (err.find(says) == std::string::npos) fail("fname", std::string(what) + ": says \"" + err + "\"");
        std::string const said = err;
        bool const have = font_have(name, err);
        bool const by_name = px >= kFontMinPx && px <= kFontMaxPx && weight == 400;      // else refused for its size or weight
        if (have == by_name) fail("fname", std::string(what) + ": font_have says " + (have ? "yes" : "no, \"" + err + "\""));
        if (p.w || !p.name.empty()) fail("fname", std::string(what) + ": touched the caller's page");
        if (px != 14 || weight != 400) return;
        std::string why;                               // the same words without a page
        if (font_have(name, why) || why != said) fail("fname", std::string(what) + ": font_have says \"" + why + "\"");
    };
    auto opens = [&](char const* what, std::string const& name, std::string const& want) {
        FontPage q;
        std::string why;
        std::vector<std::uint32_t> px;
        err.clear();
        if (!font_open(name, 14, 400, q, err)) fail("fname", std::string(what) + ": " + err);
        else if (q.family != want) fail("fname", std::string(what) + ": opens '" + q.family + "'");
        else if (!font_raster(q, px, err)) fail("fname", std::string(what) + ": the page: " + err);
        if (!font_have(name, why)) fail("fname", std::string(what) + ": font_have says no, " + why);
    };
    refused("a font that is not there", "nui test missing", 14, 400, "is not installed (Windows would use '");
    g_alias = true;
    refused("an alias of another font", "nui test alias", 14, 400, "is not installed (Windows would use '");
    g_alias = false;
    g_bitmap_font = true;
    refused("a font without outlines", "nui test", 14, 400, "not an outline");
    g_bitmap_font = false;
    refused("no name", "", 14, 400, "no font name");
    refused("a name of 256 characters", std::string(256, 'x'), 14, 400, "too long");
    if (err.size() > 100) fail("fname", "a refusal of " + std::to_string(err.size()) + " characters for a long name");
    refused("a name of 32 characters that is not there", std::string(32, 'x'), 14, 400, "is not installed (Windows would use '");
    opens("its family name", "nui style", "nui style");
    opens("its full name, another case", "NUI style full", "nui style");
    refused("the typographic family", "nui typo", 14, 400, "is not installed (Windows would use '");
    refused("the typographic family and style", "nui typo Odd", 14, 400, "is not installed (Windows would use '");
    refused("a named instance", "nui style Semi", 14, 400, "is not installed (Windows would use '");
    refused("the PostScript name", "nuistyle-PS", 14, 400, "is not installed (Windows would use '");
    std::string const longer = "nui test of a family name past thirty-one characters";
    opens("a long name", longer, longer);
    opens("a long name as Windows lists it", longer.substr(0, 31), longer);
    refused("a long name cut elsewhere", longer.substr(0, 30), 14, 400, "is not installed (Windows would use '");
    refused("a long name that differs after 31", longer.substr(0, 40), 14, 400, "is not installed (Windows would use '");
    // name tables made to cost: many records that share one string. What is read of them is bounded, and so is the text
    // of a refusal. (Bytes asked of the allocator stand for the characters read: a time would depend on the machine.)
    for (int chars : {32767, 255, 256}) {
        auto w16 = [](std::size_t at, unsigned v) { g_names[at] = (unsigned char)(v >> 8); g_names[at + 1] = (unsigned char)v; };
        unsigned const records = 5000, text = 6 + 12 * records;
        g_names.assign(text + 2 * 32767, 'n');
        w16(0, 0);
        w16(2, records);
        w16(4, text);
        for (unsigned i = 0; i < records; ++i) {
            unsigned const rec[6] = {3, 1, 0x409, 1, unsigned(2 * chars), 0};
            for (unsigned k = 0; k < 6; ++k) w16(6 + 12 * i + 2 * k, rec[k]);
        }
        InterlockedExchange(&g_new_bytes, 0);
        FontPage q;
        err.clear();
        bool const ok = font_open("nui test", 14, 400, q, err);
        long const asked = g_new_bytes, table = long(g_names.size());
        std::string const at = "5,000 names of " + std::to_string(chars) + " characters: ";
        if (asked > 2 * table + 1024 * 2 * 256) fail("fname", at + std::to_string(asked) + " bytes asked for, the table has " + std::to_string(table));
        if (err.size() > 1000) fail("fname", at + "a refusal of " + std::to_string(err.size()) + " characters");
        if (chars == 255 && ok) fail("fname", at + "taken for 'nui test'");
    }
    // lengths and offsets that point past the end, and a table cut short: refused or read by GDI's word, never read past
    Rng r(5);
    for (int i = 0; i < 300; ++i) {
        g_names.assign(std::size_t(r.in(6, 200)), 0);
        for (unsigned char& c : g_names) c = (unsigned char)(r.p(40) ? 0xFF : r.p(50) ? r.in(0, 4) : 0);
        if (g_names.size() > 14) { g_names[6] = 0; g_names[7] = 3; g_names[12] = 0; g_names[13] = 1; }
        FontPage q;
        font_open("nui test", 14, 400, q, err);
    }
    g_names.clear();
    refused("3 px", "nui test", 3, 400, "out of range");
    refused("49 px", "nui test", 49, 400, "out of range");
    refused("weight 500", "nui test", 14, 500, "weight");
    if (!font_have("NUI Test", err) || !font_open("NUI Test", 14, 400, p, err)) fail("fname", "a font that is there: " + err);
    std::string const cut("nui test\0junk", 13);           // both take a name up to its first NUL
    if (font_have(cut, err) != font_open(cut, 14, 400, p, err)) fail("fname", "font_have and font_open differ on a name with a NUL in it");
}

struct Job { FontPage const* page; std::vector<std::uint32_t> const* want; int bad; };
DWORD WINAPI raster_thread(void* v) {
    Job& j = *static_cast<Job*>(v);
    for (int i = 0; i < 40; ++i) {
        std::vector<std::uint32_t> px;
        std::string err;
        if (!font_raster(*j.page, px, err) || px != *j.want) ++j.bad;
    }
    return 0;
}

void gdi_checks() {
    std::string err;
    FontPage p;
    std::vector<std::uint32_t> px;
    if (!font_open("nui test", 16, 400, p, err) || !font_raster(p, px, err)) { fail("fgdi", err); return; }
    if (live()) fail("fgdi", std::to_string(live()) + " GDI objects left by a font that opened");
    // the nth GDI call fails, then the nth allocation: each way out gives everything back
    int gdi_n[3] {}, new_n[3] {};
    static char const* const calls[] = {"font_open", "font_raster", "font_have"};
    for (int half = 0; half < 3; ++half) {
        for (int mode = 0; mode < 2; ++mode) {
            for (int n = 1; n < 5000; ++n) {
                FontPage q;
                std::vector<std::uint32_t> t;
                bool ok = false, threw = false;
                err.clear();
                g_calls = 0;
                g_fail_call = mode ? 0 : n;
                g_new_thread = GetCurrentThreadId();
                g_new_countdown = mode ? n : 0;
                try {
                    ok = half == 0 ? font_open("nui test", 16, 400, q, err) : half == 1 ? font_raster(p, t, err) : font_have("nui test", err);
                } catch (std::bad_alloc const&) {
                    threw = true;
                }
                bool const reached = mode ? g_new_countdown == 0 : g_calls >= n;
                g_new_countdown = 0;
                g_fail_call = 0;
                if (live()) { fail("fgdi", std::to_string(live()) + " GDI objects left when " + (mode ? "allocation " : "GDI call ") + std::to_string(n) + " of " + calls[half] + " fails"); g_objs.clear(); break; }
                if (threw && (!t.empty() || q.w)) { fail("fgdi", "a throw left half a result"); break; }
                if (!reached) {                        // past the last one: all of them have failed once
                    if (!ok) fail("fgdi", "the untouched run failed: " + err);
                    break;
                }
                // the name table's read and deselecting have a fallback; the rest must say so
                if (mode && !threw) { fail("fgdi", "allocation " + std::to_string(n) + " failed and nothing was thrown"); break; }
                if (!ok && !threw && err.empty()) { fail("fgdi", "a failure without a reason"); break; }
                (mode ? new_n : gdi_n)[half] = n;
            }
        }
    }
    // both halves at once on two threads, as the host runs them
    Job j {&p, &px, 0};
    int bad = 0;
    HANDLE const th = CreateThread(nullptr, 0, raster_thread, &j, 0, nullptr);
    for (int i = 0; i < 40; ++i) {
        FontPage q;
        std::string e;
        if (!font_open("nui test", 16, 400, q, e) || !same_key(q.key, p.key) || std::memcmp(q.glyph, p.glyph, sizeof p.glyph) != 0) ++bad;
    }
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    if (bad || j.bad) fail("fgdi", std::to_string(bad) + " opens and " + std::to_string(j.bad) + " rasters differ when two threads work at once");
    if (g_wrong_thread) fail("fgdi", std::to_string(g_wrong_thread) + " uses of an object by a thread that did not make it, or after its end");
    if (g_bad_delete) fail("fgdi", std::to_string(g_bad_delete) + " fonts deleted while selected");
    if (live()) fail("fgdi", std::to_string(live()) + " GDI objects left at the end");
    std::printf("  fgdi: %ld objects made, %u left; every GDI call (%d + %d) and allocation (%d + %d) of the two halves, and of font_have (%d, %d), failed once\n",
                g_made, unsigned(live()), gdi_n[0], gdi_n[1], new_n[0], new_n[1], gdi_n[2], new_n[2]);
}

// a font people have, if there is one: never compared with fixed pixels, they are the system's own
void installed_checks() {
    for (char const* name : {"Arial", "Tahoma", "Segoe UI", "DejaVu Sans"}) {
        FontPage p;
        std::string err;
        std::vector<std::uint32_t> px;
        LARGE_INTEGER a, b, c, f;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        if (!font_open(name, 14, 400, p, err)) continue;
        QueryPerformanceCounter(&b);
        if (!font_raster(p, px, err)) { fail("fpage", err); return; }
        QueryPerformanceCounter(&c);
        double const raster_ms = double(c.QuadPart - b.QuadPart) * 1e3 / double(f.QuadPart);
        std::vector<bool> cell(px.size());
        for (int i = 0; i < kFontInked; ++i)
            for (int y = 0; y < p.glyph[i].h; ++y)
                for (int x = 0; x < p.glyph[i].w; ++x) cell[std::size_t(p.glyph[i].v + y) * p.w + p.glyph[i].u + x] = true;
        bool seen[256] {}, out = false;
        for (std::size_t i = 0; i < px.size(); ++i) {
            seen[px[i] >> 24] = true;
            if (px[i] >> 24 && !cell[i]) out = true;
        }
        int const levels = int(std::count(seen + 1, seen + 255, true));
        if (levels < 16) fail("fpage", std::string(name) + " at 14 px has " + std::to_string(levels) + " grey levels: jagged text");
        if (out) fail("fpage", std::string(name) + ": ink outside the cells");
        LARGE_INTEGER d;
        QueryPerformanceCounter(&c);
        if (!font_have(name, err)) fail("fname", std::string(name) + " opens and font_have says no: " + err);
        QueryPerformanceCounter(&d);
        std::printf("  installed font: %s, 14 px: page %d x %d, %d grey levels, open %.2f ms, raster %.2f ms, font_have %.2f ms\n", name, p.w, p.h, levels,
                    double(b.QuadPart - a.QuadPart) * 1e3 / double(f.QuadPart), raster_ms, double(d.QuadPart - c.QuadPart) * 1e3 / double(f.QuadPart));
        return;
    }
    std::printf("  installed font: none of Arial, Tahoma, Segoe UI, DejaVu Sans: skipped\n");
}

void ops_checks() {
    std::map<int, FontFace> faces;
    std::string err;
    if (!face_open("nui test", 16, 400, 1, 1, faces[5], err)) { fail("fops", err); return; }
    std::vector<Cmd> c;
    if (!ops_parse("F\t5\t10.5\t-3\t11223344\t1\tA b\nF\t5\tnan\t1e9\tFFFFFFFF\t4\tx\nF\t5\t0\t0\tFFFFFFFF\t0\t", c, err) || c.size() != 3) { fail("fops", "parse: " + err); return; }
    if (c[0].f[0] != 5 || c[0].f[1] != 10.5f || c[0].f[2] != -3 || c[0].f[3] != 1 || c[0].col != 0x44112233u || c[0].s != "A b") fail("fops", "a field of F is wrong");
    if (c[1].f[1] != 0 || c[1].f[2] != 65536.0f || c[1].f[3] != 0) fail("fops", "F's numbers are not clamped, or style 4 is not plain");
    std::vector<Cmd> bad;
    if (ops_parse("F\t5\t0\t0\tFFFFFFFF\t0", bad, err) || err != "line 1: F needs 7 fields") fail("fops", "F without a text: " + err);
    // the style: its four values, and what is none of them is plain
    struct { char const* field; float want; } const styles[] = {{"0", 0}, {"1", 1}, {"2", 2}, {"3", 3}, {"2.0", 2}, {"4", 0}, {"5", 0}, {"6", 0}, {"-1", 0}, {"-2", 0},
        {"1.5", 0}, {"2.5", 0}, {"", 0}, {"x", 0}, {"nan", 0}, {"inf", 0}, {"1e30", 0}, {"4294967298", 0}};
    for (auto const& s : styles)
        if (!ops_parse(std::string("F\t5\t0\t0\tFFFFFFFF\t") + s.field + "\tA", bad, err) || bad.size() != 1 || bad[0].f[3] != s.want)
            fail("fops", std::string("style '") + s.field + "' is not taken for " + std::to_string(int(s.want)));
    // the same quads whatever the style, but for how the glyphs are blended; the boxes of a scrolled layer too
    auto lines = [&](std::vector<int> const& st, int step, DrawList& dl, std::vector<Rect>* boxes, bool merge) {
        std::string t;
        for (std::size_t i = 0; i < st.size(); ++i)
            t += (i ? "\n" : "") + std::string("F\t5\t10\t") + std::to_string(int(i) * step) + "\tFFE0A0C0\t" + std::to_string(st[i]) + "\tLine Ag|j";
        ops_parse(t, c, err);
        dl.clear({0, 0, 500, 900});
        Ui ui {*g_assets, dl, &faces};
        if (merge) ops_replay(ui, c, nullptr, nullptr, boxes);
        else ops_draw(ui, c, nullptr, nullptr, boxes);
    };
    for (int shadow = 0; shadow < 2; ++shadow) {
        DrawList d[2];
        std::vector<Rect> box[2];
        for (int add = 0; add < 2; ++add) lines({shadow + 2 * add, shadow + 2 * add}, 20, d[add], &box[add], false);
        bool same = d[0].v.size() == d[1].v.size() && std::memcmp(d[0].v.data(), d[1].v.data(), d[0].v.size() * sizeof(Vtx)) == 0 && box[0].size() == 2 &&
                    std::memcmp(box[0].data(), box[1].data(), 2 * sizeof(Rect)) == 0;
        for (Batch const& b : d[0].batches) same = same && b.blend == 0;
        if (!same || d[0].batches.size() != 1) fail("fops", "styles " + std::to_string(shadow) + " and " + std::to_string(shadow + 2) + " differ in more than the blend");
        std::vector<int> got;
        for (Batch const& b : d[1].batches) got.push_back(b.blend);
        if (got != (shadow ? std::vector<int> {0, 1, 0, 1} : std::vector<int> {1})) fail("fops", "style " + std::to_string(shadow + 2) + "'s batches are not added, or its shadow is");
        if (d[1].blend != 0) fail("fops", "the list is left additive");
    }
    // batches after the merge: a run of one style is one, a layer of both blends two, and so is added text with shadows
    struct { std::vector<int> st; std::size_t want; } runs[] = {{{}, 1}, {{}, 1}, {{}, 2}, {{}, 2}};
    for (int i = 0; i < 20; ++i) { runs[0].st.push_back(0); runs[1].st.push_back(2); runs[2].st.push_back(i % 2 ? 2 : 0); runs[3].st.push_back(3); }
    for (auto const& q : runs) {
        DrawList dl;
        lines(q.st, 20, dl, nullptr, true);
        if (dl.batches.size() != q.want) fail("fops", "20 lines of styles " + std::to_string(q.st[0]) + " and " + std::to_string(q.st[1]) + " are " + std::to_string(dl.batches.size()) + " batches, want " + std::to_string(q.want));
    }
    // the list is reserved once: exactly one quad a byte, two with a shadow
    for (int style = 0; style < 4; ++style) {
        int const shadow = style & 1;
        std::string const text(500, 'A');
        ops_parse("F\t5\t0\t0\tFFFFFFFF\t" + std::to_string(style) + "\t" + text, c, err);
        DrawList dl;
        Ui ui {*g_assets, dl, &faces};
        ops_draw(ui, c, nullptr);
        std::size_t const want = 6 * text.size() * std::size_t(1 + shadow);
        if (dl.v.size() != want || dl.v.capacity() != want || dl.batches.size() != (style == 3 ? 2u : 1u))
            fail("fops", std::to_string(dl.v.size()) + " vertices, " + std::to_string(dl.v.capacity()) + " reserved, want " + std::to_string(want));
    }
    // nothing for a handle that is no font, or without fonts
    for (int k = 0; k < 3; ++k) {
        ops_parse(k == 0 ? "F\t6\t0\t0\tFFFFFFFF\t1\tA" : k == 1 ? "F\t1e9\t0\t0\tFFFFFFFF\t1\tA" : "F\t5\t0\t0\tFFFFFFFF\t1\tA", c, err);
        DrawList dl;
        Ui ui {*g_assets, dl, k == 2 ? nullptr : &faces};
        ops_replay(ui, c, nullptr);
        if (!dl.v.empty()) fail("fops", "something is drawn for a stale handle");
    }
}

void run(std::string const& fixtures) {
    int const f0 = g_fail;
    if (font_gdi_bound()) fail("fgdi", "gdi32 was bound before any font was opened");
    utf_checks();
    pack_checks();
    if (font_gdi_bound()) fail("fgdi", "decoding text or packing bound gdi32");
    HMODULE const gdi32 = LoadLibraryA("gdi32.dll");
    auto const add = reinterpret_cast<int(WINAPI*)(LPCWSTR, DWORD, PVOID)>(reinterpret_cast<void*>(GetProcAddress(gdi32, "AddFontResourceExW")));
    auto const del = reinterpret_cast<BOOL(WINAPI*)(LPCWSTR, DWORD, PVOID)>(reinterpret_cast<void*>(GetProcAddress(gdi32, "RemoveFontResourceExW")));
    std::wstring file;
    for (char c : fixtures + "\\nuitest.ttf") file += wchar_t((unsigned char)c);
    FontGdi* const g = font_gdi();
    if (!g || !add || !del || !add(file.c_str(), 0x10 /* FR_PRIVATE */, nullptr)) {
        fail("fpage", "cannot load " + fixtures + "\\nuitest.ttf");
        return;
    }
    std::wstring const dir = file.substr(0, file.size() - 11);      // without nuitest.ttf
    for (wchar_t const* n : {L"nuilong.ttf", L"nuistyle.ttf"})
        if (!add((dir + n).c_str(), 0x10, nullptr)) fail("fname", "cannot load nuilong.ttf or nuistyle.ttf");
    InitializeCriticalSection(&g_cs);
    g_real = *g;
    *g = FontGdi {t_create_dc, t_delete_dc, t_create_font, t_select, t_delete_object, t_text_face, t_text_metrics, t_font_data, t_glyph_indices, t_glyph_outline};
    key_checks();
    page_checks();
    name_checks();
    gdi_checks();
    *g = g_real;
    ops_checks();
    installed_checks();
    del(file.c_str(), 0x10, nullptr);
    for (wchar_t const* n : {L"nuilong.ttf", L"nuistyle.ttf"}) del((dir + n).c_str(), 0x10, nullptr);
    std::printf("  font checks (futf fpack fkey fpage fname fgdi fops): %d failed\n", g_fail - f0);
}

}  // namespace font_checks
