// font_render.hpp - test_render's checks of system fonts through the whole host (included by test_render.cpp):
//   tf     F commands: every pixel of the text is what the test font's own rule says (make_test_font.py), at scales
//          0.9 to 2, supersampled, over every window type, with shadow, clip, layer offset, UTF-8; added text by the
//          same rule as T, on light and dark; on T's baseline with metrics().base; a font with grey
//          edges draws the same pixels at every scale as at 1; a size over the page limit is stretched
//   ts     pages: shared by two modules, never drawn on the Lua or the render thread, ahead of pictures in the queue,
//          the 10 s sweep, a new device, noshare, a shared page of the wrong size, stop() and unloading while one is
//          drawn, scale changes from screen() and from the render target, the calls' refusals; a page that fails; font_have
//   tn     a module that never calls font(): no thread, no page, the reference picture
// The font is fixtures/nuitest.ttf, private to this process. At 16, 32 and 48 px all its edges are pixel edges, so what
// must be on the screen is known without a rasteriser. The grey-edge check also runs on a real font if there is one.
#pragma once

std::string g_shots;                        // --shots <dir>: pictures of real text there (nothing checks them)

bool test_font() {
    static int added = -1;
    if (added < 0) {
        HMODULE const gdi = LoadLibraryA("gdi32.dll");
        auto const add = reinterpret_cast<int(WINAPI*)(LPCSTR, DWORD, PVOID)>(reinterpret_cast<void*>(GetProcAddress(gdi, "AddFontResourceExA")));
        added = add ? add((g_fix + "\\nuitest.ttf").c_str(), FR_PRIVATE, nullptr) : 0;
    }
    return check(added > 0, g_test.c_str(), "nuitest.ttf cannot be loaded");
}

// the rule of make_test_font.py, in grid cells (1/16 em), y up from the baseline
struct Rule {
    int i, x0, w, top, bottom, adv;
    explicit Rule(int slot) : i(slot), x0(i % 3 - 1), w(4 + i % 5), top(10 + i % 3), bottom(-(i % 4)), adv(x0 + w + 1 + i % 2) {
        if (i == 199) { w = 0; adv = 4; }
    }
    bool ink(int x, int y) const {          // the cell whose lower left corner is x, y
        if (!w || x < x0 || x >= x0 + w || y < bottom || y >= top) return false;
        if (x == x0 || y == bottom) return true;
        int const b = y - bottom - 2;
        return x >= x0 + 2 && b >= 0 && b < 8 && (i >> b & 1);
    }
};
int rule_slot(char32_t c) {
    if (c == ' ' || c == 0xA0) return 199;
    if (c >= 0x21 && c <= 0x7E) return int(c) - 0x21;
    if (c >= 0xA1 && c <= 0xFF) return 94 + int(c) - 0xA1;
    static char32_t const p[] = {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC};
    for (int k = 0; k < 9; ++k) if (p[k] == c) return 189 + k;
    return '?' - 0x21;                      // not in the set, or (U+2122) not in the font
}

// Text as it must be drawn: page px P, layout px l (both whole multiples of 16), S target px and f layout px a unit.
struct Want {
    std::u32string text;
    int P, l;
    double S, f;
    double x, y;                            // units, layer offset included
    static double half_up(double v) { return std::floor(v + 0.5); }
    int left() const { return int(half_up(x * S)); }
    int base() const { return int(half_up(y * S) + half_up(13 * l / 16 * (S / f))); }
    bool ink(int px, int py) const {
        int const k = P / 16, row = base() - 1 - py;
        int const cy = row >= 0 ? row / k : -((-row + k - 1) / k);
        int pen = 0;
        for (char32_t c : text) {
            Rule const g(rule_slot(c));
            int const at = px - left() - int(half_up(pen * (S / f)));
            int const cx = at >= 0 ? at / k : -((-at + k - 1) / k);
            if (g.ink(cx, cy)) return true;
            pen += g.adv * l / 16;
        }
        return false;
    }
    int width() const { int w = 0; for (char32_t c : text) w += Rule(rule_slot(c)).adv * l / 16; return w; }
};

std::vector<std::uint32_t> grab() {
    std::vector<std::uint32_t> px;
    Back b;
    if (!b.ok) return px;
    px.reserve(std::size_t(W) * H);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) px.push_back(b.row(y)[x] & 0xFFFFFFu);
    return px;
}

// each pixel of the frame against want(x, y, what was there before the text)
template <typename Fn>
void compare(char const* what, std::vector<std::uint32_t> const& before, Fn want) {
    std::vector<std::uint32_t> const now = grab();
    if (!check(now.size() == before.size() && !now.empty(), "tf", "%s: no back buffer", what)) return;
    int bad = 0, at = -1;
    for (int i = 0; i < int(now.size()); ++i)
        if (chan_diff(now[std::size_t(i)], want(i % W, i / W, before[std::size_t(i)])) > 1 && !bad++) at = i;
    check(bad == 0, "tf", "%s: %d px wrong, the first at %d,%d: %06lx, was %06lx before the text", what, bad, at % W, at / W,
          bad ? (unsigned long)now[std::size_t(at)] : 0ul, bad ? (unsigned long)before[std::size_t(at)] : 0ul);
}
std::uint32_t mix(std::uint32_t bg, std::uint32_t fg, double a) {
    std::uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) out |= std::uint32_t(std::lround(((fg >> s) & 0xFF) * a + ((bg >> s) & 0xFF) * (1 - a))) << s;
    return out;
}

std::uint32_t plus(std::uint32_t bg, std::uint32_t light) {            // what the additive blend leaves
    std::uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) out |= std::min<std::uint32_t>(255, ((bg >> s) & 0xFF) + ((light >> s) & 0xFF)) << s;
    return out;
}

void screen(double S, double ratio = 1) {
    lua("return A.screen(%d, %d, %s, %.9g)", int(W / ratio), int(H / ratio), ratio == 1 ? "false" : "true", S);
}

// One string as T and as F, on light and on dark: what the glyphs give on black is what they add on anything, for T and
// for the added F alike, and the blended F covers by the same coverage. A 14 px page, so there are grey edges.
void t_tf_added() {
    lua("TA = A.font('nui test', 14)");
    char const* const text = "Dim text (0123) Ag";
    auto on = [&](std::uint32_t bg, std::string const& cmd) {
        lua("return A.layer(2, 1, 'R\\t30\\t30\\t400\\t80\\t%06lXFF\\n%s')", (unsigned long)bg, cmd.c_str());
        frame("tf");
        return grab();
    };
    std::uint32_t const col = 0x909078;
    std::string const h = lua("return TA");
    auto f = [&](char const* colour, int style) { return "F\\t" + h + "\\t40\\t44\\t" + colour + "\\t" + std::to_string(style) + "\\t" + text; };
    struct Kind { char const* what; std::string cmd; } const kinds[] = {{"T", std::string("T\\t40\\t44\\t909078FF\\t") + text}, {"added", f("909078FF", 2)}};
    std::vector<std::uint32_t> const cover = on(0, f("FFFFFFFF", 0));       // white blended on black: the coverage itself
    int grey = 0, bright = 0;
    for (Kind const& k : kinds) {
        std::vector<std::uint32_t> const light = on(0, k.cmd);
        int lit = 0;
        for (std::uint32_t p : light) lit += p != 0 && p != BG;
        check(lit > 300, "tf", "%s text on black: %d px", k.what, lit);
        for (std::uint32_t bg : {0x202838u, 0xC8B890u, 0xF8F0E0u}) {
            std::vector<std::uint32_t> const before = on(bg, "#");
            on(bg, k.cmd);
            char what[64];
            std::snprintf(what, sizeof(what), "%s text on %06lx", k.what, (unsigned long)bg);
            compare(what, before, [&](int x, int y, std::uint32_t b) {
                std::uint32_t const p = light[std::size_t(y) * W + x];
                bool const box = x >= 30 && x < 400 && y >= 30 && y < 80;
                bright += box && p && plus(b, p) != b;
                return box ? plus(b, p) : b;
            });
        }
    }
    for (std::uint32_t bg : {0x202838u, 0xC8B890u, 0xF8F0E0u}) {
        std::vector<std::uint32_t> const before = on(bg, "#");
        on(bg, f("909078FF", 0));
        char what[64];
        std::snprintf(what, sizeof(what), "blended text on %06lx", (unsigned long)bg);
        compare(what, before, [&](int x, int y, std::uint32_t b) {
            int const a = int(cover[std::size_t(y) * W + x] & 0xFF);
            bool const box = x >= 30 && x < 400 && y >= 30 && y < 80;
            grey += box && a > 0 && a < 255;
            return box ? mix(b, col, a / 255.0) : b;
        });
    }
    check(grey > 100 && bright > 1000, "tf", "added and blended text: %d grey and %d brightened px, this check proves nothing", grey, bright);
    lua("A.layer(2) return A.font_free(TA)");
}

// F's y = T's y + metrics().base - ascent puts both on one baseline: the last row of an E in both fonts, a pixel apart at
// most where the scale is no whole number (T is stretched from its cell, F stands on whole pixels).
void t_tf_base() {
    check(lua("return A.metrics().base") == "14", "tf", "metrics().base is %s, not 14", lua("return A.metrics().base").c_str());
    for (double s : {1.0, 2.0, 3.0, 0.9, 1.1, 1.25, 1.5, 1.75}) {
        screen(s);
        // a page of 16 px, or 32 where 16 is under the smallest size: its E stands on a pixel edge at every scale
        check(lua("TB = A.font('nui test', %.9g) return tostring(TB ~= nil)", (s > 2 ? 32 : 16) / s) == "true", "tf", "no font at scale %g", s);
        int off_max = 0;
        for (double y : {40.0, 41.0, 42.4, 43.0, 47.6}) {
            lua("local y = math.floor(%.9g + 0.5) + A.metrics().base - A.font_metrics(TB).ascent "
                "return A.layer(2, 1, ('R\\t0\\t0\\t200\\t100\\t000000FF\\nT\\t20\\t%%.9g\\tFFFFFFFF\\tEEE\\nF\\t%%d\\t100\\t%%.9g\\tFFFFFFFF\\t0\\tEEE'):format(%.9g, TB, y))", y, y);
            frame("tf");
            std::vector<std::uint32_t> const px = grab();
            auto last = [&](int x0, int x1) {
                int row = -1;
                for (int py = 0; py < int(100 * s); ++py)
                    for (int x = int(x0 * s); x < int(x1 * s); ++x)
                        if ((px[std::size_t(py) * W + x] & 0xFF) > 0x80) row = py;
                return row;
            };
            int const t = last(15, 90), f = last(95, 180), off = std::abs(t - f);
            off_max = std::max(off_max, off);
            check(t > 0 && off <= (s == std::floor(s) ? 0 : 1), "tf", "on T's baseline at scale %g, y %g: T's last row is %d, F's %d", s, y, t, f);
        }
        std::printf("  T and F on one baseline at scale %g: %d px apart at most\n", s, off_max);
        lua("A.layer(2) return A.font_free(TB)");
    }
    screen(1);
    frame("tf");
}

void t_tf() {
    Mod a;
    if (!test_font() || !load(a, "nuitest_a.dll", "A")) return;
    start(a);
    // 1. every glyph against the rule: at each scale the size that gives a 16, 32 or 48 px page
    struct Case { double f, ratio, size; int P, l; };
    Case const cases[] = {{1, 1, 16, 16, 16}, {1, 1, 32, 32, 32}, {0.9, 1, 16 / 0.9, 16, 16}, {1.1, 1, 16 / 1.1, 16, 16},
                          {1.1, 1, 48 / 1.1, 48, 48}, {1.25, 1, 12.8, 16, 16}, {1.5, 1, 32 / 1.5, 32, 32}, {2, 1, 16, 32, 32},
                          {1, 2, 16, 32, 16}, {1.25, 2, 12.8, 32, 16}, {1, 1.5, 32, 48, 32}, {0.9, 3, 16 / 0.9, 48, 16}};
    struct Line { char const* lua; std::u32string text; };
    Line const lines[] = {{"Three Paths: \\'Ag|jy\\' 0123", U"Three Paths: 'Ag|jy' 0123"},
                          {"\\195\\169\\226\\130\\172\\226\\128\\156x\\226\\132\\162\\194\\160.", U"\u00E9\u20AC\u201Cx\u2122\u00A0."},
                          {"a\\255b\\227\\129c", U"a?b?c"}};
    for (Case const& c : cases) {
        screen(c.f, c.ratio);
        frame("tf");
        double const S = c.ratio == 1 ? c.f : double(W) / int(W / c.ratio) * c.f;
        std::string const h = lua("TF = A.font('nui test', %.9g) return TF", c.size);
        if (!check(std::atof(h.c_str()) >= 2, "tf", "font at scale %g x %g: %s", c.f, c.ratio, lua("return select(2, A.font('nui test', %.9g))", c.size).c_str())) return;
        check(luan("return A.font_metrics(TF).px") == c.P, "tf", "scale %g x %g: a page of %s px, want %d", c.f, c.ratio,
              lua("return A.font_metrics(TF).px").c_str(), c.P);
        int n = 0;
        for (Line const& ln : lines) {
            Want const w {ln.text, c.P, c.l, S, c.f, 20.4 + 10.3, 11.6 + 30.7 + 40 * n, };
            char what[96];
            std::snprintf(what, sizeof(what), "line %d at scale %g x %g, %d px", ++n, c.f, c.ratio, c.P);
            lua("A.layer(2)");
            frame("tf");
            std::vector<std::uint32_t> const before = grab();
            lua("A.layer(2, 1, ('F\\t%%d\\t10.3\\t%.9g\\tFFE0A0FF\\t0\\t%s'):format(TF)) return A.layer_pos(2, 20.4, 11.6)", w.y - 11.6, ln.lua);
            frame("tf");
            compare(what, before, [&](int x, int y, std::uint32_t bg) { return w.ink(x, y) ? 0xFFE0A0u : bg; });
            double const fw = luan("return A.font_w(TF, '%s')", ln.lua);
            check(std::fabs(fw - w.width() / c.f) < 0.01, "tf", "%s: font_w %g, want %g", what, fw, w.width() / c.f);
        }
        check(lua("local m, n = A.font_metrics(TF), 0 for i = 1, 96 do n = n + m.adv[i] end "
                  "return ('%%d %%.2f %%.2f %%.2f %%.2f'):format(#m.adv, n, m.height, m.ascent, m.cap)") == [&] {
                  double sum = 0;
                  for (int ch = 0x20; ch < 0x80; ++ch) sum += Rule(rule_slot(char32_t(ch))).adv * c.l / 16;
                  char b[96];
                  std::snprintf(b, sizeof(b), "96 %.2f %.2f %.2f %.2f", sum / c.f, 17 * c.l / 16 / c.f, 13 * c.l / 16 / c.f, 10 * c.l / 16 / c.f);
                  return std::string(b);
              }(), "tf", "scale %g x %g: metrics %s", c.f, c.ratio,
              lua("local m = A.font_metrics(TF) return #m.adv .. ' ' .. m.height .. ' ' .. m.ascent .. ' ' .. m.cap").c_str());
        lua("A.layer(2) A.layer_pos(2, 0, 0) return A.font_free(TF)");
    }
    // 2. on every window type: the exact colour, light and dark, whatever is under it; the shadow; half transparent
    screen(1);
    lua("TF = A.font('nui test', 16)");
    Want const w {U"Window (Ag)", 16, 16, 1, 1, 90, 100};
    for (int t = 1; t <= 8; ++t) {
        lua("A.wintype(%d) A.layer(2) A.layer(1, 0, 'W\\t60\\t60\\t400\\t200\\tTitle')", t);
        frame("tf");
        std::vector<std::uint32_t> const before = grab();
        for (std::uint32_t col : {0xF0F0FFu, 0x201008u}) {
            char what[64];
            std::snprintf(what, sizeof(what), "%06lx on window type %d", (unsigned long)col, t);
            lua("A.layer(2, 1, ('F\\t%%d\\t90\\t100\\t%06lXFF\\t1\\tWindow (Ag)'):format(TF))", (unsigned long)col);
            frame("tf");
            compare(what, before, [&](int x, int y, std::uint32_t bg) { return w.ink(x, y) ? col : w.ink(x - 1, y - 1) ? 0u : bg; });
        }
        lua("A.layer(2, 1, ('F\\t%%d\\t90\\t100\\tFF804080\\t1\\tWindow (Ag)'):format(TF))");
        frame("tf");
        compare("half transparent with a shadow", before, [&](int x, int y, std::uint32_t bg) {
            if (w.ink(x - 1, y - 1)) bg = mix(bg, 0, 128 / 255.0);
            return w.ink(x, y) ? mix(bg, 0xFF8040, 128 / 255.0) : bg;
        });
        for (int shadow = 0; shadow < 2; ++shadow)
            for (int al : {255, 128}) {
                char what[64];
                std::snprintf(what, sizeof(what), "%s text on window type %d, alpha %d", shadow ? "the shadow of added" : "added", t, al);
                lua("A.layer(2, 1, ('F\\t%%d\\t90\\t100\\t604020%02X\\t%d\\tWindow (Ag)'):format(TF))", al, 2 + shadow);
                frame("tf");
                compare(what, before, [&](int x, int y, std::uint32_t bg) {
                    if (shadow && w.ink(x - 1, y - 1)) bg = mix(bg, 0, al / 255.0);
                    return w.ink(x, y) ? plus(bg, mix(0, 0x604020, al / 255.0)) : bg;
                });
            }
    }
    lua("A.wintype(6) A.layer(1)");
    t_tf_added();
    t_tf_base();
    // 3. cut by a C rectangle and by the layer's, through glyphs, at whole and fractional scales
    for (double f : {1.0, 1.1, 1.25}) {
        screen(f);
        lua("A.font_free(TF) TF = A.font('nui test', %.9g) A.layer(2)", 16 / f);
        frame("tf");
        std::vector<std::uint32_t> const before = grab();
        lua("A.layer(2, 1, ('C\\t53\\t0\\t141\\t900\\nF\\t%%d\\t40\\t40\\tFFFFFFFF\\t0\\tClipped text here'):format(TF)) "
            "return A.layer_pos(2, 0, 0, 0, 46, 900, 53)");
        frame("tf");
        Want const cw {U"Clipped text here", 16, 16, f, f, 40, 40};
        auto in = [&](int p, double lo, double hi) { return p + 0.5 >= lo * f && p + 0.5 < hi * f; };
        compare("clipped", before, [&](int x, int y, std::uint32_t bg) { return in(x, 53, 141) && in(y, 46, 53) && cw.ink(x, y) ? 0xFFFFFFu : bg; });
        lua("return A.layer_pos(2, 0, 0)");
    }
    // 4. grey edges: single letters of a 14 px page are the same pixels at every scale as at 1 (no blur, no doubled or
    // missing row), and so are whole lines where the layout is the same
    lua("A.layer(2)");
    std::vector<std::string> fonts {"nui test"};
    for (char const* name : {"Tahoma", "Arial", "Liberation Sans", "DejaVu Sans"})
        if (std::atof(lua("local h = A.font('%s', 14) if h then A.font_free(h) end return h", name).c_str()) >= 2) { fonts.push_back(name); break; }
    if (fonts.size() == 1) std::printf("  no real font on this system: the grey-edge check ran on the test font alone\n");
    std::string const letters = "AaBbgQqRrSsWwyz&@%358";
    constexpr int kPitch = 44, kCell = 30;
    for (std::string const& name : fonts) {
        std::vector<std::uint32_t> ref[3];
        int greys = 0;
        for (double const* s : {new double[2] {1, 1}, new double[2] {0.9, 1}, new double[2] {1.1, 1}, new double[2] {1.25, 1},
                                new double[2] {1.33, 1}, new double[2] {1.75, 1}, new double[2] {1, 2}, new double[2] {1.25, 1.6}}) {
            screen(s[0], s[1]);
            frame("tf");
            double const S = s[1] == 1 ? s[0] : double(W) / int(W / s[1]) * s[0];
            lua("TF = A.font('%s', %.9g)", name.c_str(), 14 / S);
            std::string ops;
            for (std::size_t i = 0; i < letters.size(); ++i) {
                char b[96];
                std::snprintf(b, sizeof(b), "F\\t'..TF..'\\t%.9g\\t%.9g\\tFFFFFFFF\\t0\\t%c\\n", (30 + kPitch * int(i % 20)) / S, (30 + kPitch * int(i / 20)) / S, letters[i]);
                ops += b;
            }
            char b[128];
            std::snprintf(b, sizeof(b), "F\\t'..TF..'\\t%.9g\\t%.9g\\tFFFFFFFF\\t0\\tThe quick brown fox (0123)", 30.3 / S, 200.4 / S);
            lua("return A.layer(2, 1, '%s%s')", ops.c_str(), b);
            frame("tf");
            // the line's top moves by the rounding of the ascent when the layout is at another size: find the ink's top
            std::vector<std::uint32_t> const px = grab();
            auto cut = [&](int x0, int y0, int x1, int y1) {
                int top = y0;
                for (; top < y1; ++top) {
                    bool any = false;
                    for (int x = x0; x < x1; ++x) any = any || px[std::size_t(top) * W + x] != BG;
                    if (any) break;
                }
                std::vector<std::uint32_t> out;
                for (int y = top; y < top + kCell; ++y) for (int x = x0; x < x1; ++x) out.push_back(px[std::size_t(y) * W + x]);
                return out;
            };
            std::vector<std::uint32_t> const row0 = cut(20, 20, 20 + 20 * kPitch, 70), row1 = cut(20, 66, 20 + 20 * kPitch, 110), line = cut(20, 190, 500, 230);
            if (ref[0].empty()) {
                ref[0] = row0; ref[1] = row1; ref[2] = line;
                for (std::uint32_t p : row0) greys += p != BG && p != 0xFFFFFF;
            }
            check(row0 == ref[0] && row1 == ref[1], "tf", "'%s' 14 px letters at scale %g x %g are not the pixels of scale 1", name.c_str(), s[0], s[1]);
            if (s[1] == 1) check(line == ref[2], "tf", "'%s' 14 px line at scale %g is not the pixels of scale 1", name.c_str(), s[0]);
            lua("A.layer(2) return A.font_free(TF)");
            delete[] s;
        }
        check(greys > 100, "tf", "'%s' 14 px has %d grey pixels: no smoothing", name.c_str(), greys);
        std::printf("  '%s' 14 px: %d letters the same at 8 scales, %d grey px in the first row\n", name.c_str(), int(letters.size()), greys);
    }
    // 5. above 48 px: the 48 px page, stretched; the metrics are the real size's
    screen(1);
    std::string const big = lua("TF = A.font('nui test', 64) local m = A.font_metrics(TF) return ('%%d %%g %%g'):format(m.px, m.height, m.ascent)");
    std::string const sharp = lua("return tostring(A.font_metrics(TF).sharp) .. ' ' .. tostring(select(2, A.font('nui test', 48)).sharp), A.font_free((A.font('nui test', 48)))");
    check(sharp == "false true", "tf", "sharp of 64 and 48 units: %s, want false true", sharp.c_str());
    check(big == "48 68 52", "tf", "64 units: page px, height, ascent %s, want 48 68 52", big.c_str());
    lua("A.layer(2)");
    frame("tf");
    std::vector<std::uint32_t> const before = grab();
    lua("A.layer(2, 1, ('F\\t%%d\\t100\\t100\\tFFFFFFFF\\t0\\tAg'):format(TF))");
    frame("tf");
    {
        Want const bw {U"Ag", 64, 64, 1, 1, 100, 100};
        std::vector<std::uint32_t> const now = grab();
        int bad = 0;                        // pixels whose whole neighbourhood is ink or clear must be so
        for (int y = 90; y < 200; ++y)
            for (int x = 90; x < 260; ++x) {
                int n = 0;
                for (int j = -1; j <= 1; ++j) for (int i = -1; i <= 1; ++i) n += bw.ink(x + i, y + j);
                std::uint32_t const p = now[std::size_t(y) * W + x];
                bad += (n == 9 && chan_diff(p, 0xFFFFFF) > 1) || (n == 0 && p != before[std::size_t(y) * W + x]);
            }
        check(bad == 0, "tf", "64 px text from the 48 px page: %d px wrong", bad);
    }
    lua("return A.font_free(TF)");
    // pictures
    if (!g_shots.empty() && fonts.size() > 1) {
        lua("A.layer(2)");
        struct Shot { char const* name; double f, ratio; };
        for (Shot const& s : {Shot {"1", 1, 1}, Shot {"0.9", 0.9, 1}, Shot {"1.1", 1.1, 1}, Shot {"1.25", 1.25, 1}, Shot {"1_supersampled_2", 1, 2}})
            for (int dark = 0; dark < 2; ++dark) {
                screen(s.f, s.ratio);
                frame("tf");
                double const S = s.f * s.ratio;
                std::string code = "local o = {} local y = 14 ";
                code += dark ? "o[1] = 'R\\t0\\t0\\t600\\t300\\tE8E4D8FF' " : "o[1] = 'W\\t0\\t0\\t600\\t300\\tFonts' y = 22 ";
                code += "for _, s in ipairs({12, 14, 16, 24}) do local h, m = A.font('" + fonts[1] + "', s) for st = 0, 1 do "
                        "o[#o + 1] = ('F\\t%d\\t16\\t%g\\t" + std::string(dark ? "201810FF" : "F0F0F0FF") + "\\t%d\\t%d px%s: The quick brown fox jumps over 0123456789, \\195\\169\\226\\130\\172')"
                        ":format(h, y, st, s, st == 1 and ' + shadow' or '') y = y + m.height + 3 end end "
                        "return A.layer(3, 5, table.concat(o, '\\n'))";
                std::string const r = lua("%s", code.c_str());
                frame("tf");
                std::vector<std::uint32_t> const px = grab();
                int const pw = std::min(W, int(600 * S)), ph = std::min(H, int(300 * S));
                std::string const base = g_shots + "\\F_" + (dark ? "dark_on_light" : "light_on_dark") + "_scale_" + s.name;
                pngw::save(base + ".png", pngw::encode(pw, ph, 3, [&](int x, int y) { return 0xFF000000u | px[std::size_t(y) * W + x]; }));
                pngw::save(base + "_x3.png", pngw::encode(900, 600, 3, [&](int x, int y) { return 0xFF000000u | px[std::size_t(y / 3) * W + x / 3]; }));
                lua("A.layer(3) for _, s in ipairs({12, 14, 16, 24}) do A.font_free((A.font('%s', s))) end", fonts[1].c_str());
            }
        std::printf("  pictures in %s\n", g_shots.c_str());
    }
    stop(a);
    free_lib(a);
    cache_empty("tf");
}

// the text the tests of ts draw, and what must be there (page px 16 at scale 1)
std::string ts_text(char const* mod, char const* font, double y) {
    return lua("return %s.layer(2, 1, 'F\\t' .. %s .. '\\t40\\t%.9g\\tFFFFFFFF\\t0\\tShared page')", mod, font, y);
}
int ts_off(double y, int P = 16, int l = 16, double S = 1, double f = 1) {      // pixels of the line that are not the rule's
    Want const w {U"Shared page", P, l, S, f, 40, y};
    std::vector<std::uint32_t> const px = grab();
    int off = 0, ink = 0;
    for (int py = w.base() - 14 * P / 16; py < w.base() + 5 * P / 16; ++py)
        for (int x = 20; x < std::min(W, 40 + 200 * P / 16); ++x) {
            bool const i = w.ink(x, py);
            ink += i;
            off += px[std::size_t(py) * W + x] != (i ? 0xFFFFFFu : BG);
        }
    return ink ? off : -1;
}

void t_ts() {
    Mod a, b;
    if (!test_font() || !load(a, "nuitest_a.dll", "A") || !load(b, "nuitest_b.dll", "B")) return;
    NcHeader* const h = cache_map(1);
    auto pages = [&] { return int(entries(h, NC_FONT).size()); };
    auto entry = [&]() -> NcEntry& { return nc_detail::entries(h)[entries(h, NC_FONT)[0]]; };
    // refusals
    check(lua("return select(2, A.font('nui test', 16))") == "font: start() first", "ts", "font() before start()");
    check(lua("return tostring(A.font_have('nui test')) .. tostring(A.font_have('No Such Font 7'))") == "truefalse", "ts", "font_have before start()");
    start(a);
    start(b);
    lua("A.prof() B.prof()");
    // font_have: font()'s answer for every name, false for what is no name, and nothing made
    check(lua("local bad = '' for _, n in ipairs({'nui test', 'NUI TEST', 'No Such Font 7', '', (' '):rep(40), ('x'):rep(100000), '\\255\\254', 'nui test\\0x', "
              "'Arial', 'Tahoma', 'Liberation Sans', 'MS Shell Dlg', 'Courier', 'System'}) do local have, h = A.font_have(n), A.font(n, 16) "
              "if have ~= (h ~= nil) then bad = bad .. ' ' .. n:sub(1, 20) end if h then A.font_free(h) end end return bad") == "", "ts", "font_have and font() differ");
    lua("A.prof()");
    check(lua("return tostring(A.font_have()) .. tostring(A.font_have(nil)) .. tostring(A.font_have(5)) .. tostring(A.font_have({})) .. tostring(A.font_have(true)) .. "
              "tostring(A.font_have(print)) .. tostring(A.font_have('nui test', 'more', {}))") == "falsefalsefalsefalsefalsefalsetrue", "ts", "font_have of what is no name");
    check(lua("local p, s = A.prof(), A.status() return s.fonts .. ' ' .. p.font_opens .. ' ' .. p.font_pages_bg .. ' ' .. s.decodes_pending .. ' ' .. s.native_errors") == "0 0 0 0 0",
          "ts", "font_have made something");
    advance(NUICACHE_GRACE_MS + 100);        // the pages of the fonts opened above, if any was made
    frame("ts");
    for (int i = 0; i < 100 && pages(); ++i) { Sleep(5); advance(NUICACHE_GRACE_MS + 100); frame("ts"); }
    struct Refusal { char const* args; char const* why; };
    for (Refusal const& r : {Refusal {"'No Such Font 7', 16", "not installed"}, {"'nui test', 5", "size out of range"}, {"'nui test', 65", "size out of range"},
                             {"'nui test', 0/0", "size out of range"}, {"'nui test', 16, 500", "weight"}, {"16, 16", "expects"}, {"'nui test'", "expects"}, {"'', 16", "no font name"}}) {
        std::string const got = lua("local h, why = A.font(%s) return tostring(h) .. ' ' .. tostring(why)", r.args);
        check(got.rfind("nil ", 0) == 0 && got.find(r.why) != std::string::npos, "ts", "font(%s): %s", r.args, got.c_str());
    }
    check(pages() == 0 && luan("return A.status().fonts") == 0, "ts", "a refused font left something");
    // 1. one page for two modules; the second one's is not drawn again; the same arguments, the same handle
    lua("FA = A.font('nui test', 16)");
    ts_text("A", "FA", 40);
    frame("ts");
    check(ts_off(40) == 0, "ts", "a's text: %d px off", ts_off(40));
    lua("FB = B.font('nui test', 16)");
    ts_text("B", "FB", 80);
    frame("ts");
    check(ts_off(40) == 0 && ts_off(80) == 0, "ts", "both texts: %d and %d px off", ts_off(40), ts_off(80));
    if (!check(pages() == 1, "ts", "%d pages for one font", pages())) return;
    check(entry().holders == (bit(a) | bit(b)) && refs(static_cast<IUnknown*>(entry().obj)) == 1, "ts", "holders %08lx", (unsigned long)entry().holders);
    std::string const pa = lua("local p = A.prof() return p.font_pages_bg .. ' ' .. p.decodes_worker .. ' ' .. p.reads_render");
    std::string const pb = lua("local p = B.prof() return p.font_pages_bg .. ' ' .. p.decodes_worker .. ' ' .. p.reads_render .. ' ' .. p.holds");
    check(pa == "1 0 0" && pb == "0 0 0 1", "ts", "pages drawn on the decode, Lua, render thread: a %s, b %s (want 1 0 0, then 0 0 0 and 1 hold)", pa.c_str(), pb.c_str());
    check(lua("return A.font('nui test', 16) == FA and A.font('nui test', 16, 700) ~= FA and A.status().fonts == 2") == "true", "ts", "handles of one font");
    lua("A.font_free((A.font('nui test', 16, 700)))");
    check(lua("return tostring(A.tex_free(FA))") == "nil" && lua("return A.status().fonts .. ' ' .. A.status().pictures") == "1 0", "ts", "tex_free took a font");
    frame("ts");
    check(ts_off(40) == 0, "ts", "the text after tex_free(font)");
    // 2. unheld, found again within 10 s, then swept
    lua("A.font_free(FA) B.font_free(FB)");
    frame("ts");
    check(ts_off(40) != 0 && inked(Rect {20, 30, 400, 100}) == 0, "ts", "a freed font is still drawn");
    advance(5000);
    frame("ts");
    lua("A.prof() FA = A.font('nui test', 16)");
    ts_text("A", "FA", 40);
    frame("ts");
    check(ts_off(40) == 0 && luan("return A.prof().font_pages_bg") == 0, "ts", "within the grace time the page was drawn again");
    lua("A.font_free(FA)");
    frame("ts");
    int const kept = int(entries(h, NC_FONT, 16 | 400L << 16).size());
    advance(NUICACHE_GRACE_MS + 100);
    frame("ts");
    check(kept == 1 && pages() == 0, "ts", "%d page before, %d after the grace time", kept, pages());
    // 3. font() does not wait for the glyphs, and they go ahead of the pictures in the queue
    InterlockedExchange(&g_decode_ms, 150);
    lua("A.prof() P1 = A.tex_load([[%s\\pic.png]], 41, 41) P2 = A.tex_load([[%s\\pic.png]], 42, 42) P3 = A.tex_load([[%s\\pic.png]], 43, 43)", g_fix.c_str(), g_fix.c_str(), g_fix.c_str());
    lua("FA = A.font('nui test', 16)");
    double const pending = luan("return A.status().decodes_pending");
    check(pending == 4 && luan("return A.prof().decodes_worker") == 0, "ts", "after font() %g jobs wait (want 4: three pictures and the page)", pending);
    ts_text("A", "FA", 40);
    int before_page = -1;
    for (int i = 0; i < 400 && before_page < 0; ++i) {
        frame_render_thread("ts");
        if (pages()) before_page = int(entries(h, NC_PICTURE).size());
        else Sleep(5);
    }
    InterlockedExchange(&g_decode_ms, 0);
    check(before_page >= 0 && before_page <= 1, "ts", "%d pictures were ready before the page (one was being decoded)", before_page);
    check(ts_off(40) == 0, "ts", "the page from the decode thread: %d px off", ts_off(40));
    lua("A.tex_free(P1) A.tex_free(P2) A.tex_free(P3)");
    frame("ts");
    // 4. a new device while Lua is idle: the render thread asks and waits, and never draws a glyph itself
    IDirect3DDevice8* const d1 = g_dev;
    IDirect3DDevice8* const d2 = make_device();
    if (check(d2 != nullptr, "ts", "second device")) {
        ULONG const base2 = refs(d2);
        g_dev = d2;
        lua("A.prof()");
        // the atlas is Lua's to read again too: its second passes here
        for (int i = 0; i < 6; ++i) { frame_render_thread("ts"); advance(700); }
        int const idle = pages();
        double const reads = luan("local p = A.prof() return p.reads_render - 1");      // the atlas, after its second
        check(idle == 0 && reads <= 0, "ts", "with Lua idle for 4 s the render thread made %d pages (%g reads)", idle, reads);
        for (int i = 0; i < 200 && !pages(); ++i) { Sleep(5); lua("A.status()"); frame_render_thread("ts"); }
        check(pages() == 1 && ts_off(40) == 0, "ts", "the page on the new device: %d, %d px off", pages(), ts_off(40));
        g_dev = d1;
        for (int i = 0; i < 3; ++i) { frame("ts"); lua("A.status()"); }      // the atlas first, then the page
        frame("ts");
        check(ts_off(40) == 0 && refs(d2) == base2, "ts", "back on the first device: %d px off, the other's refcount %lu (%lu)", ts_off(40), refs(d2), base2);
        d2->Release();
    }
    // 5. a shared page of another size than this module's table: a page of its own, found at font() and in a draw
    for (int late = 0; late < 2; ++late) {
        if (!check(pages() == 1, "ts", "%d pages", pages())) break;
        NcEntry& e = entry();
        std::uint16_t const w0 = e.w;
        if (late) e.fmt = 777;
        else e.w = 64;
        lua("FB = B.font('nui test', 16)");
        e.fmt = 1;
        e.w = 64;
        ts_text("B", "FB", 80);
        frame("ts");
        lua("B.status()");
        frame("ts");
        check(ts_off(80) == 0 && luan("return B.status().cache.private_textures") == 1, "ts", "%s: a page of the wrong size: %d px off, %s private textures",
              late ? "in a draw" : "at font()", ts_off(80), lua("return B.status().cache.private_textures").c_str());
        e.w = w0;
        lua("B.layer(2) B.font_free(FB)");
        frame("ts");
    }
    // 6. noshare
    stop(b);
    start(b, "noshare");
    lua("FB = B.font('nui test', 16)");
    ts_text("B", "FB", 80);
    frame("ts");
    check(ts_off(80) == 0 && !(entry().holders & bit(b)) && luan("return B.status().cache.private_textures") >= 1, "ts", "noshare: %d px off", ts_off(80));
    stop(b);
    start(b);
    // 7. scale: from screen(), with the layer left as it was
    std::string const m0 = lua("local m = A.font_metrics(FA) return m.px .. ' ' .. m.height .. ' ' .. m.adv[34]");
    lua("A.prof()");
    screen(2);
    frame("ts");
    std::string const m1 = lua("local m = A.font_metrics(FA) return m.px .. ' ' .. m.height .. ' ' .. m.adv[34]");
    check(ts_off(40, 32, 32, 2, 2) == 0 && m0 == "16 17 " + m0.substr(6) && m1 == "32" + m0.substr(2), "ts", "screen(f = 2): %d px off, metrics %s then %s",
          ts_off(40, 32, 32, 2, 2), m0.c_str(), m1.c_str());
    screen(1);
    frame("ts");
    check(ts_off(40) == 0, "ts", "screen(f = 1) again: %d px off", ts_off(40));
    // from the render target: Lua is told nothing, its metrics stay, the next call into the module makes the page
    stop(a);
    free_lib(a);                            // a module that has not seen a frame yet
    if (!load(a, "nuitest_a.dll", "A")) return;
    start(a);
    screen(1, 2);                           // the window is half the back buffer
    lua("FA = A.font('nui test', 16)");
    ts_text("A", "FA", 40);
    lua("A.prof()");
    frame("ts");
    frame("ts");
    lua("return A.wtread()");
    frame("ts");
    std::string const m2 = lua("local m = A.font_metrics(FA) return m.px .. ' ' .. m.height .. ' ' .. m.adv[34]");
    check(ts_off(40, 32, 16, 2, 1) == 0 && m2 == "32" + m0.substr(2), "ts", "supersampled: %d px off, metrics %s (scale 1: %s)", ts_off(40, 32, 16, 2, 1), m2.c_str(), m0.c_str());
    for (int i = 0; i < 5; ++i) { frame("ts"); lua("A.status()"); }
    std::string const once = lua("local p = A.prof() return p.font_opens .. ' ' .. tostring(p.font_pages_bg <= 2)");   // the first page may end after prof()
    check(once == "1 true", "ts", "one change of size opened the font %s times", once.c_str());
    {   // targets of other sizes, drawn on because none is the back buffer: nothing follows them at once
        MidTarget mid;
        for (int i = 0; i < 40; ++i) { advance(17); mid.call(); lua("A.status()"); }
        check(luan("return A.prof().font_opens") == 0, "ts", "a font made for a target that came and went");
        frame("ts");
        lua("A.status()");
        frame("ts");
        check(ts_off(40, 32, 16, 2, 1) == 0, "ts", "the back buffer again: %d px off", ts_off(40, 32, 16, 2, 1));
    }
    screen(1);
    // 8. eight fonts, not nine; stale handles draw nothing and are refused
    lua("for i = 1, 7 do A.font('nui test', 16 + i) end");
    check(lua("return select(2, A.font('nui test', 30))").find("too many fonts") != std::string::npos, "ts", "a ninth font");
    lua("STALE = FA A.stop()");
    check(lua("return tostring(A.font_metrics(STALE)) .. tostring(A.font_w(STALE, 'x')) .. tostring(A.font_free(STALE))") == "nilnilnil", "ts", "a handle after stop()");
    start(a);
    ts_text("A", "STALE", 40);
    lua("A.screen(%d, %d) FA = A.font('nui test', 16)", W, H);
    frame("ts");
    check(inked(Rect {20, 30, 400, 70}) == 0 && lua("return FA ~= STALE") == "true", "ts", "a stale handle draws");
    lua("A.font_free(FA)");
    // 9. a page that could not be drawn: font() again asks for it once more, at most every 2 s; the handle stays
    advance(NUICACHE_GRACE_MS + 100);                       // the pages of before are gone from the cache
    frame("ts");
    InterlockedExchange(&g_throw_site, 22);
    lua("A.prof() FA = A.font('nui test', 16)");
    ts_text("A", "FA", 40);
    frame("ts");
    lua("A.status()");
    frame("ts");
    check(g_throw_site == 0 && inked(Rect {20, 30, 400, 70}) == 0, "ts", "the page was to fail");
    lua("for i = 1, 50 do A.font('nui test', 16) end");
    frame("ts");
    std::string const early = lua("local p = A.prof() return p.font_pages_bg .. ' ' .. p.font_opens");
    advance(2100);
    std::string const same = lua("local r = true for i = 1, 50 do r = r and A.font('nui test', 16) == FA end return r");
    frame("ts");
    lua("A.status()");
    frame("ts");
    std::string const later = lua("local p = A.prof() return p.font_pages_bg .. ' ' .. p.font_opens");
    check(ts_off(40) == 0 && same == "true", "ts", "a page that failed once: %d px off after font() again, the same handle: %s", ts_off(40), same.c_str());
    check(early == "1 1" && later == "1 1", "ts", "a page that failed: pages and opens %s in 50 calls at once, %s in 50 calls 2 s later (want 1 1 both)",
          early.c_str(), later.c_str());
    lua("A.font_free(FA)");
    advance(NUICACHE_GRACE_MS + 100);
    frame("ts");
    InterlockedExchange(&g_throw_extra, 1000);              // always
    InterlockedExchange(&g_throw_site, 22);
    lua("A.prof() FA = A.font('nui test', 16)");
    for (int i = 0; i < 100; ++i) { lua("A.font('nui test', 16)"); advance(100); frame("ts"); }
    double const tries = luan("return A.prof().font_pages_bg");
    InterlockedExchange(&g_throw_extra, 0);
    InterlockedExchange(&g_throw_site, 0);
    check(tries >= 4 && tries <= 6, "ts", "a page that always fails was asked for %g times in 10 s of font() every frame", tries);
    lua("A.font_free(FA)");
    // 10. stop() and FreeLibrary while a page is drawn
    InterlockedExchange(&g_decode_ms, 200);
    lua("B.font('nui test', 22)");
    free_lib(b);                            // no stop(): the thread keeps the module until it is out
    for (int i = 0; i < 400 && GetModuleHandleA("nuitest_b.dll"); ++i) Sleep(20);
    check(!GetModuleHandleA("nuitest_b.dll"), "ts", "the module is still loaded after its page was drawn");
    InterlockedExchange(&g_decode_ms, 3000);
    lua("A.font('nui test', 21)");
    Sleep(100);
    DWORD const t0 = GetTickCount();
    stop(a);
    DWORD const waited = GetTickCount() - t0;
    InterlockedExchange(&g_decode_ms, 0);
    check(waited < 1500, "ts", "stop() waited %lu ms for a page", (unsigned long)waited);
    for (int i = 0; i < 400 && luan("return A.prof().decode_threads") > 0; ++i) Sleep(20);
    free_lib(a);
    cache_empty("ts");
}

// the page of the test font at 16 px against golden_fmt.json: the same bytes on every system (called by e7)
void font_golden() {
    if (!test_font()) return;
    lua("FG = A.font('nui test', 16)");
    frame("e7");
    std::vector<int> const e = entries(cache_map(1), NC_FONT);
    if (check(e.size() == 1, "fmt", "%d font pages", int(e.size()))) {
        int w = 0, h = 0;
        std::vector<std::uint32_t> const px = tex_pixels(nc_detail::entries(cache_map(1))[e[0]].obj, w, h);
        golden_kind("font", nc_detail::entries(cache_map(1))[e[0]].fmt, "font.hash", nc_fnv1a64(px.data(), px.size() * 4));
    }
    lua("return A.font_free(FG)");
}

void t_tn() {
    Mod a;
    if (!load(a, "nuitest_a.dll", "A")) return;
    start(a);
    lua("A.prof()");
    lua("A.layer(3, 0, 'T\\t40\\t900\\tFFFFFFFF\\tno fonts here')");       // no picture either: no thread at all
    frame("tn");
    check(lua("local p, s = A.prof(), A.status() return p.decode_threads .. ' ' .. p.decodes_bg .. ' ' .. p.font_opens .. ' ' .. s.fonts") == "0 0 0 0", "tn",
          "a module without fonts: threads, jobs, opens, fonts %s", lua("local p, s = A.prof(), A.status() return p.decode_threads .. ' ' .. p.decodes_bg .. ' ' .. p.font_opens .. ' ' .. s.fonts").c_str());
    lua("A.layer(3)");
    scene(a, kX[0]);
    frame("tn");
    check(hash_rect(region(kX[0])) == g_ref && entries(cache_map(1), NC_FONT).empty(), "tn", "the reference scene differs, or a font page exists");
    stop(a);
    free_lib(a);
    cache_empty("tn");
}
