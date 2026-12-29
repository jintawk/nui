// test_build.cpp - the layer build path of nui 1.2.0 (parse in place, quad colour fast paths, batch
// merge, reserve) against the reference: the same library compiled with NUI_TEST_REFERENCE, which keeps
// the code of before 1.2.0 (the old parser, every quad colour lerped, no merge). build_build_test.sh
// builds this file twice:
//
//   test_build_ref.exe dump  <install> <fixtures> <ref.bin>   reference library: writes every record
//   test_build.exe     check <install> <fixtures> <ref.bin>   library under test: compares every record,
//                                                             then the checks only the new code has
//   test_build*.exe    bench <install> <fixtures>             us per layer (median), batches
//   test_build.exe     hdinstall <install> <out> [scale]      an HD texture pack's copy of the install
//                                                             (1.3.1, see hd_checks), for test_render
//
// Records (both builds make them in the same order from the same inputs):
//   parse    every real layer text (fixtures/layers: five captured HUD states) and 4,000 fuzzed
//            texts: ok, err, every Cmd field bit for bit
//   quad     random quads straight into DrawList::quad (clip stacks, offsets, one-colour and gradient
//            corners, fractional / huge / inf / NaN coordinates): every vertex and batch byte
//   draw     every real layer through ops_draw (no merge), unclipped and under six clips that cut
//            window bodies, gradients, text and gauges: every vertex and batch byte
// Checks of the new code alone (check mode):
//   merge    on every draw record and on 3,000 random lists: the merged list is a permutation of the
//            quads with their states, every pair of overlapping quads keeps its order, batches tile the
//            list, no two neighbours share a state, never more batches; equal byte for byte to the
//            phase-1 prototype (native agent's merge_list, verbatim below); ops_replay = ops_draw + merge
//   scroll   a layer built from the commands in its clip only equals the full build byte for byte
//   order    the search for a moved quad that has to be drawn over another (order_broken) against one that compares
//            every moved quad with every quad: the same answer, and the same list drawn, on random lists
//   num      the integer fast path against float(atof) for every integer -9,999,999..9,999,999, "-0",
//            leading zeros; the colour fast path against strtoul on 2,000,000 random 8-digit colours
//   1.2.6    the code review's fixes in pure functions, before the records (review_checks): decode sig
//            pic read clamp title recipe assets handles; 1.2.10 fmt; 1.3.1 hd (an HD texture pack);
//            1.4.0 jpeg (fixtures/prog.jpg and base.jpg, pixel for pixel)
//   fonts    src/font.cpp: futf fpack fkey fpage fname fgdi fops (font_checks.hpp)
// A failure prints "FAIL [tag] ..." (tags: parse quad draw merge num and the 1.2.6 ones) and the exit code is 1.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "assets.hpp"
#include "cache.hpp"
#include "client.hpp"
#include "face.hpp"
#include "ops.hpp"
#include "pages.hpp"
#include "textures.hpp"
#include "ui.hpp"
#ifndef NUI_TEST_REFERENCE
#include "../src/d3d8_backend.cpp"       // for what it keeps to itself: scale_and_fit, order_broken, merge_moved
#endif

#include "png_write.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace nui;

namespace {

int g_fail = 0;
void fail(char const* tag, std::string const& what) {
    if (++g_fail <= 40) std::printf("FAIL [%s] %s\n", tag, what.c_str());
}

// ---- deterministic random ---------------------------------------------------------------------------
struct Rng {
    std::uint64_t s;
    explicit Rng(std::uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
    std::uint32_t next() {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return std::uint32_t(s >> 11);
    }
    int in(int lo, int hi) { return lo + int(next() % std::uint32_t(hi - lo + 1)); }
    bool p(int pct) { return int(next() % 100) < pct; }
};

// ---- serialisation ----------------------------------------------------------------------------------
void put(std::string& o, void const* p, std::size_t n) { o.append(static_cast<char const*>(p), n); }
template <typename T>
void putv(std::string& o, T const& v) { put(o, &v, sizeof v); }

std::string ser_cmds(bool ok, std::string const& err, std::vector<Cmd> const& cmds) {
    std::string o;
    putv(o, ok);
    putv(o, std::uint32_t(err.size()));
    o += err;
    putv(o, std::uint32_t(cmds.size()));
    for (Cmd const& c : cmds) {
        putv(o, c.k);
        put(o, c.f, sizeof c.f);
        putv(o, c.col);
        putv(o, std::uint32_t(c.s.size()));
        o += c.s;
    }
    return o;
}

std::string ser_dl(DrawList const& dl) {
    std::string o;
    putv(o, std::uint32_t(dl.v.size()));
    if (!dl.v.empty()) put(o, dl.v.data(), dl.v.size() * sizeof(Vtx));
    putv(o, std::uint32_t(dl.batches.size()));
    for (Batch const& b : dl.batches) {
        putv(o, b.tex); putv(o, b.filter); putv(o, b.blend); putv(o, b.first); putv(o, b.count);
    }
    return o;
}

// ---- the record stream: written by the reference, compared by the build under test --------------------
struct Stream {
    bool writing = false;
    std::FILE* f = nullptr;
    long records = 0, compared = 0;
    void rec(char const* tag, std::string const& name, std::string const& bytes) {
        ++records;
        if (writing) {
            std::uint32_t n = std::uint32_t(name.size()), b = std::uint32_t(bytes.size());
            std::fwrite(&n, 4, 1, f); std::fwrite(name.data(), 1, n, f);
            std::fwrite(&b, 4, 1, f); std::fwrite(bytes.data(), 1, b, f);
            return;
        }
        std::uint32_t n = 0, b = 0;
        std::string rn, rb;
        if (std::fread(&n, 4, 1, f) != 1) { fail(tag, name + ": reference stream ended"); return; }
        rn.resize(n);
        if (n && std::fread(&rn[0], 1, n, f) != n) { fail(tag, name + ": reference stream short"); return; }
        if (std::fread(&b, 4, 1, f) != 1) { fail(tag, name + ": reference stream short"); return; }
        rb.resize(b);
        if (b && std::fread(&rb[0], 1, b, f) != b) { fail(tag, name + ": reference stream short"); return; }
        ++compared;
        if (rn != name) { fail(tag, "record order: got " + name + ", reference has " + rn); return; }
        if (rb != bytes) {
            std::size_t at = 0;
            while (at < rb.size() && at < bytes.size() && rb[at] == bytes[at]) ++at;
            char m[160];
            std::snprintf(m, sizeof m, "%s differs from the reference (%u vs %u bytes, first difference at byte %u)",
                          name.c_str(), unsigned(bytes.size()), unsigned(rb.size()), unsigned(at));
            fail(tag, m);
        }
    }
};

// ---- fixtures -----------------------------------------------------------------------------------------
struct FixLayer {
    int id = 0, z = 0;
    float ox = 0, oy = 0;
    bool clip = false;
    Rect c {0, 0, 0, 0};
    std::string text;
};
struct FixState {
    std::string name;
    std::vector<FixLayer> layers;
};

std::vector<FixState> load_fixtures(std::string const& dir) {
    std::vector<FixState> out;
    for (char const* name : {"still", "busy", "flashing", "next", "soak"}) {
        std::ifstream fi(dir + "\\layers\\" + name + ".layers", std::ios::binary);
        if (!fi) { fail("parse", std::string("missing fixture ") + name); continue; }
        std::stringstream ss;
        ss << fi.rdbuf();
        std::string const all = ss.str();
        FixState st;
        st.name = name;
        std::size_t pos = all.find('\n') + 1;              // SCREEN line
        while (pos < all.size()) {
            std::size_t const nl = all.find('\n', pos);
            std::string const hdr = all.substr(pos, nl - pos);
            FixLayer L;
            int clip = 0;
            unsigned n = 0;
            if (std::sscanf(hdr.c_str(), "LAYER %d %d %f %f %d %f %f %f %f %u", &L.id, &L.z, &L.ox, &L.oy, &clip, &L.c.x0, &L.c.y0,
                            &L.c.x1, &L.c.y1, &n) != 10) { fail("parse", "bad fixture header " + hdr); break; }
            L.clip = clip != 0;
            L.text = all.substr(nl + 1, n);
            pos = nl + 1 + n + 1;
            st.layers.push_back(L);
        }
        out.push_back(st);
    }
    return out;
}

// ---- inputs -------------------------------------------------------------------------------------------
std::string rnum(Rng& r) {
    static char const* const odd[] = {"", " ", "  7", "7 ", "-0", "+5", "-", "1e3", "-2.5e-1", "0x10", "inf", "-inf", "nan",
                                      "1.5", "-12.75", "007", "-0000012", "99999999", "12345678", "3.4e38", "1e39", "\r",
                                      " \r", ".5", "5.", "1,5", "abc", "12abc", "\x01", "  -0", "2", "2.0", "1"};
    int const k = r.in(0, 9);
    char b[64];
    if (k < 4) { std::snprintf(b, sizeof b, "%d", r.in(-4000, 4000)); return b; }
    if (k < 6) { std::snprintf(b, sizeof b, "%.*f", r.in(1, 4), (int(r.next() % 800000) - 400000) / 97.0); return b; }
    if (k < 7) { std::snprintf(b, sizeof b, "%d", int(r.next()) >> r.in(0, 31)); return b; }
    if (k < 8) { std::string s(std::size_t(r.in(60, 90)), '1'); return s; }    // longer than the stack buffer
    return odd[r.next() % (sizeof odd / sizeof *odd)];
}
std::string rcol(Rng& r) {
    static char const* const odd[] = {"", "FFF", "ffffffff", "FFFFFFFFF", "0x12345678", "-1", " 12345678", "1234567g", "AbCdEf01",
                                      "80808080 ", "00000000", "7fffffff", "+0000FFFF"};
    if (r.p(70)) {
        char b[16];
        std::snprintf(b, sizeof b, r.p(50) ? "%08X" : "%08x", unsigned(r.next() ^ (r.next() << 16)));
        return b;
    }
    return odd[r.next() % (sizeof odd / sizeof *odd)];
}
std::string rtext(Rng& r) {
    std::string s;
    int const n = r.in(0, 14);
    for (int i = 0; i < n; ++i) {
        int const k = r.in(0, 9);
        s += k < 7 ? char(r.in(0x20, 0x7E)) : k == 7 ? ' ' : k == 8 ? char(r.in(0x80, 0xFF)) : char(r.in(1, 31) == 9 ? 1 : r.in(1, 31));
    }
    if (r.p(5)) s += std::string(1, '\0') + "after-nul";
    return s;
}
std::string rline(Rng& r) {
    static char const kinds[] = "WTHRQIGCcF";
    char const k = r.p(97) ? kinds[r.next() % 10] : char(r.in(0x21, 0x7E));
    std::vector<std::string> f;
    f.push_back(std::string(1, k) + (r.p(3) ? "x" : ""));
    auto nums = [&](int n) { for (int i = 0; i < n; ++i) f.push_back(rnum(r)); };
    switch (k) {
    case 'W': nums(4); f.push_back(rtext(r)); if (r.p(50)) f.push_back(r.p(50) ? "1" : rnum(r)); break;
    case 'T': nums(2); f.push_back(rcol(r)); f.push_back(rtext(r)); break;
    case 'H': nums(3); f.push_back(rcol(r)); f.push_back(rtext(r)); break;
    case 'R': nums(4); f.push_back(rcol(r)); break;
    case 'Q': f.push_back(r.p(80) ? "0" : rnum(r)); nums(8); f.push_back(rcol(r)); f.push_back(r.p(70) ? std::to_string(r.in(0, 7)) : rnum(r)); break;
    case 'I': nums(3); f.push_back(r.p(70) ? std::to_string(r.in(4096, 4200)) : rnum(r)); f.push_back(rcol(r)); if (r.p(50)) f.push_back(r.p(60) ? "2" : rnum(r)); break;
    case 'G': nums(4); f.push_back(rnum(r)); f.push_back(rcol(r)); break;
    case 'C': nums(4); break;
    case 'F': nums(3); f.push_back(rcol(r)); f.push_back(r.p(70) ? std::to_string(r.in(0, 4)) : rnum(r)); f.push_back(rtext(r)); break;
    default: break;
    }
    if (r.p(4) && f.size() > 1) f.pop_back();                 // too few fields
    if (r.p(4)) f.push_back(rnum(r));                          // an extra field
    if (r.p(2)) f[0].clear();                                  // a line starting with a tab
    std::string s;
    for (std::size_t i = 0; i < f.size(); ++i) s += (i ? "\t" : "") + f[i];
    if (r.p(3)) s = "#" + s;
    if (r.p(5)) s += "\r";
    return s;
}
std::string rdoc(Rng& r) {
    std::string s;
    int const n = r.in(0, 30);
    for (int i = 0; i < n; ++i) {
        if (r.p(5)) s += r.p(50) ? "" : "\r";                  // empty / CR-only line
        else s += rline(r);
        if (i + 1 < n || r.p(50)) s += "\n";
    }
    return s;
}
std::string mutate(Rng& r, std::string s) {
    int const n = r.in(1, 8);
    for (int i = 0; i < n && !s.empty(); ++i) {
        std::size_t const at = r.next() % s.size();
        switch (r.in(0, 4)) {
        case 0: s[at] = char(r.in(0, 255)); break;
        case 1: s.insert(at, 1, '\t'); break;
        case 2: s.erase(at, 1); break;
        case 3: s.insert(at, "\r\n"); break;
        default: s[at] = ' '; break;
        }
    }
    return s;
}
std::vector<std::string> fuzz_docs() {
    Rng r(12345);
    std::vector<std::string> d;
    d.push_back("");
    d.push_back("\n");
    d.push_back("\r\n");
    d.push_back("c");
    d.push_back("#only a comment");
    d.push_back("R\t1\t2\t3\t4\tFFFFFFFF");
    d.push_back("R\t1\t2\t3\t4\tFFFFFFFF\n");
    d.push_back("R\t1\t2\t3\t4\tFFFFFFFF\r\n\r\nR\t\t\t \t4\t");
    d.push_back(std::string("T\t1\t2\tFFFFFFFF\tab\0cd\n", 22));
    for (int i = 0; i < 4000; ++i) d.push_back(rdoc(r));
    return d;
}

#ifndef NUI_TEST_REFERENCE                                  // the merge is only checked in the library's build
// ---- reference merge: the phase-1 prototype (p1_native, native/src/d3d8_backend.cpp merge_list), verbatim
void proto_merge(std::vector<Vtx>& v, std::vector<Batch> const& in, std::vector<Batch>& out) {
    struct Q { float x0, y0, x1, y1; uint32_t at; };
    struct B { Batch b; std::vector<Q> q; float x0, y0, x1, y1; };
    std::vector<B> bs;
    for (Batch const& b : in) {
        for (uint32_t i = b.first; i < b.first + b.count; i += 6) {
            Q q {v[i].x, v[i].y, v[i].x, v[i].y, i};
            for (int k = 1; k < 6; ++k) {
                q.x0 = std::min(q.x0, v[i + k].x); q.x1 = std::max(q.x1, v[i + k].x);
                q.y0 = std::min(q.y0, v[i + k].y); q.y1 = std::max(q.y1, v[i + k].y);
            }
            int last_ov = -1;
            for (int j = int(bs.size()) - 1; j >= 0 && last_ov < 0; --j) {
                B const& c = bs[j];
                if (!(q.x0 < c.x1 && c.x0 < q.x1 && q.y0 < c.y1 && c.y0 < q.y1)) continue;
                for (Q const& o : c.q)
                    if (q.x0 < o.x1 && o.x0 < q.x1 && q.y0 < o.y1 && o.y0 < q.y1) { last_ov = j; break; }
            }
            int dest = -1;
            for (int j = int(bs.size()) - 1; j >= std::max(last_ov, 0); --j)
                if (bs[j].b.tex == b.tex && bs[j].b.filter == b.filter && bs[j].b.blend == b.blend) { dest = j; break; }
            if (dest < 0) {
                bs.push_back(B {Batch {b.tex, b.filter, b.blend, 0, 0}, {}, q.x0, q.y0, q.x1, q.y1});
                dest = int(bs.size()) - 1;
            }
            B& d = bs[dest];
            d.q.push_back(q);
            d.x0 = std::min(d.x0, q.x0); d.y0 = std::min(d.y0, q.y0); d.x1 = std::max(d.x1, q.x1); d.y1 = std::max(d.y1, q.y1);
        }
    }
    std::vector<Vtx> nv;
    nv.reserve(v.size());
    out.clear();
    for (B const& b : bs) {
        Batch nb = b.b;
        nb.first = uint32_t(nv.size());
        for (Q const& q : b.q) for (int k = 0; k < 6; ++k) nv.push_back(v[q.at + k]);
        nb.count = uint32_t(nv.size()) - nb.first;
        out.push_back(nb);
    }
    v.swap(nv);
}

// ---- the merge's invariants ---------------------------------------------------------------------------
struct QBox { float x0, y0, x1, y1; };
QBox qbox(std::vector<Vtx> const& v, std::size_t q) {
    QBox b {v[q * 6].x, v[q * 6].y, v[q * 6].x, v[q * 6].y};
    for (std::size_t k = q * 6 + 1; k < q * 6 + 6; ++k) {
        b.x0 = std::min(b.x0, v[k].x); b.x1 = std::max(b.x1, v[k].x);
        b.y0 = std::min(b.y0, v[k].y); b.y1 = std::max(b.y1, v[k].y);
    }
    return b;
}
bool tiles(DrawList const& d) {
    uint32_t at = 0;
    for (Batch const& b : d.batches) {
        if (b.first != at || b.count % 6) return false;
        at += b.count;
    }
    return at == d.v.size();
}
std::vector<std::string> blocks(DrawList const& d) {      // per quad: its state and its six vertices
    std::vector<std::string> o(d.v.size() / 6);
    for (Batch const& b : d.batches)
        for (uint32_t i = b.first; i < b.first + b.count; i += 6) {
            std::string& s = o[i / 6];
            putv(s, b.tex); putv(s, b.filter); putv(s, b.blend);
            put(s, &d.v[i], 6 * sizeof(Vtx));
        }
    return o;
}
// returns false (and says why) unless m is a valid merge of raw
bool check_merge(DrawList const& raw, DrawList const& m, std::string const& name) {
    if (!tiles(raw)) return true;                          // merge_batches leaves these alone (checked separately)
    if (!tiles(m) || m.v.size() != raw.v.size()) { fail("merge", name + ": merged batches do not tile the list"); return false; }
    if (m.batches.size() > raw.batches.size()) { fail("merge", name + ": more batches after the merge"); return false; }
    for (std::size_t i = 1; i < m.batches.size(); ++i) {
        Batch const& a = m.batches[i - 1];
        Batch const& b = m.batches[i];
        if (a.tex == b.tex && a.filter == b.filter && a.blend == b.blend) {
            fail("merge", name + ": two neighbouring batches with one state"); return false;
        }
    }
    std::vector<std::string> const rb = blocks(raw), mb = blocks(m);
    std::map<std::string, std::deque<int>> where;
    for (std::size_t i = 0; i < rb.size(); ++i) where[rb[i]].push_back(int(i));
    std::vector<int> pos(rb.size(), -1);
    for (std::size_t j = 0; j < mb.size(); ++j) {
        auto it = where.find(mb[j]);
        if (it == where.end() || it->second.empty()) { fail("merge", name + ": a merged quad (with its state) is not in the list"); return false; }
        pos[std::size_t(it->second.front())] = int(j);
        it->second.pop_front();
    }
    std::vector<QBox> bx(rb.size());
    for (std::size_t i = 0; i < rb.size(); ++i) bx[i] = qbox(raw.v, i);
    for (std::size_t i = 0; i < rb.size(); ++i)
        for (std::size_t j = i + 1; j < rb.size(); ++j) {
            QBox const& a = bx[i];
            QBox const& b = bx[j];
            if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1 && pos[i] > pos[j] && rb[i] != rb[j]) {
                char w[200];
                std::snprintf(w, sizeof w, "%s: quads %u and %u overlap ([%g,%g]x[%g,%g] / [%g,%g]x[%g,%g]) and swapped order",
                              name.c_str(), unsigned(i), unsigned(j), a.x0, a.x1, a.y0, a.y1, b.x0, b.x1, b.y0, b.y1);
                fail("merge", w);
                return false;
            }
        }
    for (std::size_t i = 0; i < rb.size(); ++i)
        if (!(bx[i].x0 <= bx[i].x1 && bx[i].y0 <= bx[i].y1)) {          // a NaN coordinate: left in order
            if (ser_dl(m) != ser_dl(raw)) { fail("merge", name + ": a list with a NaN coordinate was reordered"); return false; }
            return true;
        }
    DrawList p = raw;
    proto_merge(p.v, raw.batches, p.batches);
    if (ser_dl(p) != ser_dl(m)) { fail("merge", name + ": differs from the phase-1 prototype merge"); return false; }
    return true;
}
#endif

// ---- order: d3d8_backend.cpp's search among moved quads -----------------------------------------------------
#ifndef NUI_TEST_REFERENCE
// the answer by definition: every moved quad against every quad on the other side of it than it was drawn
bool order_broken_all(std::vector<Vtx> const& v, std::vector<Batch> const& batches,
                      std::vector<uint32_t> const& order, std::vector<uint32_t> const& moved) {
    if (moved.empty() || order.size() != v.size() / 6) return false;      // nothing moved, or never reordered
    for (Batch const& b : batches)                         // merged twice before: not sure, so merge again
        if (!std::is_sorted(order.begin() + b.first / 6, order.begin() + (b.first + b.count) / 6)) return true;
    for (uint32_t m : moved) {
        float x0 = v[m].x, y0 = v[m].y, x1 = v[m + 5].x, y1 = v[m + 5].y;
        uint32_t const mine = order[m / 6];
        for (Batch const& b : batches) {
            uint32_t from = b.first / 6, to = (b.first + b.count) / 6;
            if (m >= b.first && m < b.first + b.count) continue;
            auto const at = uint32_t(std::lower_bound(order.begin() + from, order.begin() + to, mine) - order.begin());
            if (b.first < m) from = at; else to = at;
            for (uint32_t i = from * 6; i < to * 6; i += 6) {
                float ax = v[i].x, ay = v[i].y, bx = ax, by = ay;
                for (uint32_t k = i + 1; k < i + 6; ++k) {
                    ax = std::min(ax, v[k].x); ay = std::min(ay, v[k].y);
                    bx = std::max(bx, v[k].x); by = std::max(by, v[k].y);
                }
                if (!(ax >= x1 || bx <= x0 || ay >= y1 || by <= y0)) return true;
            }
        }
    }
    return false;
}

void order_checks() {
    Rng r(4711);
    float const scales[] = {0.6f, 0.75f, 0.9f, 1.1f, 1.25f, 1.33f, 1.5f, 1.75f};
    int yes = 0, no = 0, merged = 0;
    // lists as the renderer makes them: outlined boxes with text and pictures, merged, scaled and fitted
    for (int round = 0; round < 3000; ++round) {
        DrawList dl;
        int const n = r.in(1, round % 10 == 0 ? 400 : 60), w = r.in(40, 900), h = r.in(40, 700);
        for (int i = 0; i < n; ++i) {
            float const x = float(r.in(0, w)) + (r.p(30) ? 0.5f : 0.0f), y = float(r.in(0, h)) + (r.p(30) ? 0.37f : 0.0f);
            float const bw = float(r.in(1, 60)), bh = float(r.in(1, 40));
            auto const solid = [&](float x0, float y0, float x1, float y1) {
                dl.quad(kTexAtlas, kPoint, x0, y0, x1, y1, kWhiteX + 2, kWhiteY + 2, kWhiteX + 6, kWhiteY + 6, 0xFF00FF00u);
            };
            dl.blend = r.p(40);
            if (r.p(50)) dl.quad(r.p(50) ? int(kTexAtlas) : r.in(2, 5), r.p(80) ? kPoint : kLinear, x, y, x + bw, y + bh, 0, 0, bw, bh, 0xFFFFFFFFu);
            if (r.p(30)) solid(x, y, x + bw, y + bh);
            if (r.p(60)) {
                solid(x - 1, y - 1, x + bw + 1, y);
                solid(x - 1, y + bh, x + bw + 1, y + bh + 1);
                solid(x - 1, y, x, y + bh);
                solid(x + bw, y, x + bw + 1, y + bh);
            }
            if (round % 4 == 0 && r.p(5)) merge_batches(dl);      // and drawn into after a merge
        }
        merge_batches(dl);
        std::vector<Vtx> v = dl.v;
        std::vector<uint32_t> moved;
        scale_and_fit(v, dl.batches, scales[r.in(0, 7)], moved);
        if (dl.order.empty() || moved.empty()) continue;
        ++merged;
        bool const want = order_broken_all(v, dl.batches, dl.order, moved), got = order_broken(v, dl.batches, dl.order, moved);
        ++(want ? yes : no);
        if (want != got) { fail("order", "list " + std::to_string(round) + ": " + (got ? "found" : "missed") + " a quad on the wrong side"); continue; }
        std::vector<Batch> ba = dl.batches, bb = dl.batches;      // and what is drawn then
        std::vector<Vtx> a = v, b = v;
        if (want) merge_moved(a, ba, dl.order);
        if (got) merge_moved(b, bb, dl.order);
        if (a.size() != b.size() || std::memcmp(a.data(), b.data(), a.size() * sizeof(Vtx)) != 0 || ba.size() != bb.size()) fail("order", "list " + std::to_string(round) + ": drawn otherwise");
    }
    // any list: quads anywhere (also turned round, empty or without end), any order that is sorted within its batches or not, any quads moved
    int ryes = 0, rno = 0;
    float const inf = HUGE_VALF;
    for (int round = 0; round < 20000; ++round) {
        uint32_t const n = uint32_t(r.in(1, round % 20 == 0 ? 700 : 150));
        float const span = float(r.p(50) ? r.in(20, 800) : r.in(800, 20000)), size = float(r.in(1, 60));
        std::vector<Vtx> v(n * 6);
        for (uint32_t q = 0; q < n; ++q) {
            float x0 = float(r.in(0, 1000)) * span / 1000, y0 = float(r.in(0, 1000)) * span / 1000;
            float x1 = x0 + float(r.in(0, 100)) * size / 100, y1 = y0 + float(r.in(0, 100)) * size / 100;
            if (r.p(2)) std::swap(x0, x1);
            if (r.in(0, 999) == 0) x1 = inf;
            for (int c = 0; c < 6; ++c) {
                v[q * 6 + uint32_t(c)] = Vtx {};
                v[q * 6 + uint32_t(c)].x = c == 1 || c == 4 || c == 5 ? x1 : x0;
                v[q * 6 + uint32_t(c)].y = c == 2 || c == 3 || c == 5 ? y1 : y0;
            }
        }
        std::vector<uint32_t> order(n), moved;
        for (uint32_t q = 0; q < n; ++q) order[q] = q;
        for (int k = r.p(20) ? 0 : r.in(1, 60); k > 0; --k) std::swap(order[r.next() % n], order[r.next() % n]);
        std::vector<Batch> batches;
        for (uint32_t at = 0; at < n;) {
            uint32_t const c = std::min(n - at, uint32_t(r.in(1, r.p(50) ? 3 : 200)));
            batches.push_back(Batch {int(batches.size()), 0, 0, at * 6, c * 6});
            if (!r.p(1)) std::sort(order.begin() + at, order.begin() + at + c);
            at += c;
        }
        int const some = r.in(1, 100);
        for (uint32_t q = 0; q < n; ++q)
            if (r.p(some) && v[q * 6].x < v[q * 6 + 5].x && v[q * 6].y < v[q * 6 + 5].y) moved.push_back(q * 6);
        bool const want = order_broken_all(v, batches, order, moved), got = order_broken(v, batches, order, moved);
        ++(want ? ryes : rno);
        if (want != got) fail("order", "random list " + std::to_string(round) + ": " + (got ? "found" : "missed") + " a quad on the wrong side");
    }
    std::printf("  order: %d fitted lists, %d with a quad on the wrong side; %d random lists, %d with one\n", merged, yes, ryes + rno, ryes);
    if (yes < 50 || no < 50 || ryes < 500 || rno < 500) fail("order", "the lists do not cover both answers");
}
#endif

// ---- builds -------------------------------------------------------------------------------------------
Assets* g_assets = nullptr;
TextureStore g_store;

void build(FixLayer const& L, Rect const* clip, DrawList& out, bool merge) {
    Rect const c = clip ? *clip : L.c;
    bool const has = clip || L.clip;
    out.clear(has ? Rect {c.x0 + L.ox, c.y0 + L.oy, c.x1 + L.ox, c.y1 + L.oy} : Rect {-1e9f, -1e9f, 1e9f, 1e9f});
    out.ox = L.ox;
    out.oy = L.oy;
    std::vector<Cmd> cmds;
    std::string err;
    ops_parse(L.text.data(), L.text.size(), cmds, err);
    Ui ui {*g_assets, out};
    if (merge) ops_replay(ui, cmds, &g_store, nullptr);
    else ops_draw(ui, cmds, &g_store, nullptr);
}

Rect const kClips[] = {{3, 5, 150.5f, 60.25f}, {40, 17.5f, 333, 200}, {0, 100, 2000, 101.5f},
                       {57.3f, -10, 58.9f, 400}, {-20, 9.75f, 5000, 30.125f}, {200.5f, 0.5f, 260.25f, 390.75f}};

void random_quads(Rng& r, DrawList& dl, int n) {
    dl.clear(r.p(70) ? Rect {-1e9f, -1e9f, 1e9f, 1e9f} : Rect {float(r.in(-50, 50)), float(r.in(-50, 50)), float(r.in(100, 600)), float(r.in(100, 600))});
    auto coord = [&]() -> float {
        int const k = r.in(0, 99);
        if (k < 50) return float(r.in(-40, 700));
        if (k < 80) return float(r.in(-400, 7000)) / 8.0f;
        if (k < 95) return (int(r.next() % 2000000) - 1000000) / 1777.0f;
        if (k < 97) return r.p(50) ? 3e38f : -3e38f;
        if (k < 99) return r.p(50) ? INFINITY : -INFINITY;
        return NAN;
    };
    for (int i = 0; i < n; ++i) {
        int const k = r.in(0, 99);
        if (k < 6) { dl.push_clip({coord(), coord(), coord(), coord()}); continue; }
        if (k < 10) { dl.pop_clip(); continue; }
        if (k < 13) { dl.ox = float(r.in(-30, 30)) / (r.p(50) ? 1 : 4); dl.oy = float(r.in(-30, 30)) / (r.p(50) ? 1 : 3); continue; }
        if (k < 18) { dl.blend = r.in(0, 1); continue; }
        uint32_t c[4];
        int const kind = r.in(0, 3);
        c[0] = r.next() ^ (r.next() << 7);
        for (int j = 1; j < 4; ++j) c[j] = kind == 0 ? c[0] : kind == 1 && j == 1 ? c[0] : kind == 2 && j == 2 ? c[0] : r.next() ^ (r.next() << 9);
        float const x0 = coord(), y0 = coord();
        float const x1 = r.p(85) ? x0 + float(r.in(1, 300)) / (r.p(60) ? 1 : 7) : coord();
        float const y1 = r.p(85) ? y0 + float(r.in(1, 300)) / (r.p(60) ? 1 : 7) : coord();
        dl.quad(r.in(0, 3), r.in(0, 3), x0, y0, x1, y1, coord(), coord(), coord(), coord(), c);
    }
}

#ifndef NUI_TEST_REFERENCE
// a random list for the merge alone: few states, heavy overlap, edges that touch
void random_merge_list(Rng& r, DrawList& dl) {
    dl.clear();
    int const n = r.in(1, 400);
    int const span = r.in(20, 600);
    int const states = r.in(1, 6);
    for (int i = 0; i < n; ++i) {
        int const s = r.in(0, states - 1);
        dl.blend = s & 1;
        float const x0 = float(r.in(0, span)) / (r.p(80) ? 1 : 2), y0 = float(r.in(0, span / 3 + 1)) / (r.p(80) ? 1 : 2);
        float const w = float(r.in(1, 64)), h = float(r.in(1, 24));
        dl.quad(s >> 1, r.p(90) ? 0 : 2, x0, y0, x0 + w, y0 + h, 0, 0, w, h, 0xFFFFFFFFu);
    }
}
#endif

double qpc_us() {
    static LARGE_INTEGER f {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1e6 / double(f.QuadPart);
}

// ---- the record run (both builds) ----------------------------------------------------------------------
void records(Stream& s, std::vector<FixState> const& fx) {
    // parse
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers) {
            std::vector<Cmd> cmds;
            std::string err;
            bool const ok = ops_parse(L.text.data(), L.text.size(), cmds, err);
            s.rec("parse", "parse:" + st.name + "/" + std::to_string(L.id), ser_cmds(ok, err, cmds));
        }
    std::vector<std::string> const docs = fuzz_docs();
    Rng mr(777);
    for (std::size_t i = 0; i < docs.size(); ++i) {
        std::vector<Cmd> cmds;
        std::string err;
        bool const ok = ops_parse(docs[i].data(), docs[i].size(), cmds, err);
        s.rec("parse", "parse:fuzz" + std::to_string(i), ser_cmds(ok, err, cmds));
        std::vector<Cmd> c2;
        std::string e2;
        bool const ok2 = ops_parse(docs[i], c2, e2);          // the std::string form agrees with the pointer form
        if (ser_cmds(ok, err, cmds) != ser_cmds(ok2, e2, c2)) fail("parse", "fuzz" + std::to_string(i) + ": the two ops_parse forms disagree");
    }
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers)
            for (int k = 0; k < 6; ++k) {
                std::string const m = mutate(mr, L.text);
                std::vector<Cmd> cmds;
                std::string err;
                bool const ok = ops_parse(m.data(), m.size(), cmds, err);
                s.rec("parse", "parse:mut:" + st.name + "/" + std::to_string(L.id) + "/" + std::to_string(k), ser_cmds(ok, err, cmds));
            }
    // quad
    Rng qr(4242);
    for (int i = 0; i < 3000; ++i) {
        DrawList dl;
        random_quads(qr, dl, qr.in(1, 80));
        s.rec("quad", "quad:" + std::to_string(i), ser_dl(dl));
    }
    // draw (no merge), real layers, unclipped and clipped; then the fuzz texts that parse
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers)
            for (int k = -1; k < int(sizeof kClips / sizeof *kClips); ++k) {
                DrawList dl;
                build(L, k < 0 ? nullptr : &kClips[k], dl, false);
                s.rec("draw", "draw:" + st.name + "/" + std::to_string(L.id) + "/" + std::to_string(k), ser_dl(dl));
            }
    for (std::size_t i = 0; i < docs.size(); ++i) {
        std::vector<Cmd> cmds;
        std::string err;
        if (!ops_parse(docs[i], cmds, err)) continue;
        bool huge = false;                                     // a window of 1e8 x 1e8 is billions of quads, before and after
        for (Cmd const& c : cmds)
            if (c.k == 'W' && !(std::fabs(c.f[2]) <= 5000 && std::fabs(c.f[3]) <= 5000)) huge = true;
        if (huge) continue;
        DrawList dl;
        if (i % 3 == 0) dl.clear({10.25f, -5, 300.5f, 77.75f});
        Ui ui {*g_assets, dl};
        ops_draw(ui, cmds, &g_store, nullptr);
        s.rec("draw", "draw:fuzz" + std::to_string(i), ser_dl(dl));
    }
}

// ---- checks of the new code alone ----------------------------------------------------------------------
#ifndef NUI_TEST_REFERENCE
// The backend merges a list again inside a draw (thin quads moved at a fractional scale) while the Lua thread builds:
// both at once must give what each gives alone. A crash is a failure of the check too.
struct MergeThread { std::vector<DrawList> const* raw; std::vector<std::string> const* want; volatile LONG stop, wrong, n; };
DWORD WINAPI merge_thread_main(void* p) {
    MergeThread& m = *static_cast<MergeThread*>(p);
    for (std::size_t i = 0; !m.stop; i = (i + 1) % m.raw->size()) {
        DrawList d = (*m.raw)[i];
        merge_batches(d);
        if (ser_dl(d) != (*m.want)[i]) InterlockedIncrement(&m.wrong);
        InterlockedIncrement(&m.n);
    }
    return 0;
}
// Two threads in one list's memory break the heap, and stdio with it, so the line is written without either; and the
// damage can end as an exception nobody catches (std::terminate, then abort) as well as a fault. One run in about
// fifteen of the fault variant died without a line while this used printf and watched for faults only.
void merge_thread_died() {
    static char const msg[] = "FAIL [merge] a crash while two threads merge\n";
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, sizeof msg - 1, &n, nullptr);
    TerminateProcess(GetCurrentProcess(), 1);
}
LONG WINAPI merge_thread_crash(EXCEPTION_POINTERS*) { merge_thread_died(); return EXCEPTION_EXECUTE_HANDLER; }
void merge_thread_abort(int) { merge_thread_died(); }
void merge_thread_checks(std::vector<FixState> const& fx) {
    std::vector<DrawList> raw;
    std::vector<std::string> want;
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers) {
            raw.emplace_back();
            build(L, nullptr, raw.back(), false);
            DrawList m = raw.back();
            merge_batches(m);
            want.push_back(ser_dl(m));
        }
    MergeThread m {&raw, &want, 0, 0, 0};
    std::fflush(stdout);
    LPTOP_LEVEL_EXCEPTION_FILTER const old = SetUnhandledExceptionFilter(&merge_thread_crash);
    std::terminate_handler const old_term = std::set_terminate(&merge_thread_died);
    void (*const old_abort)(int) = std::signal(SIGABRT, &merge_thread_abort);
    HANDLE const th = CreateThread(nullptr, 0, &merge_thread_main, &m, 0, nullptr);
    long wrong = 0, n = 0;
    for (DWORD const t0 = GetTickCount(); GetTickCount() - t0 < 700 || (m.n < 200 && GetTickCount() - t0 < 10000); ++n) {
        DrawList d = raw[std::size_t(n) % raw.size()];
        merge_batches(d, true);
        wrong += ser_dl(d) != want[std::size_t(n) % raw.size()];
    }
    m.stop = 1;
    if (th) { WaitForSingleObject(th, INFINITE); CloseHandle(th); }
    SetUnhandledExceptionFilter(old);
    std::set_terminate(old_term);
    std::signal(SIGABRT, old_abort);
    if (wrong || m.wrong || !m.n)
        fail("merge", "two threads merging at once: " + std::to_string(wrong) + " of " + std::to_string(n) + " lists wrong on the Lua thread, " + std::to_string(m.wrong) +
             " of " + std::to_string(m.n) + " in the draw");
    std::printf("  merge: %ld and %ld lists merged on two threads at once\n", n, long(m.n));
}

// A scrolled layer built from the commands in its clip only (ops_replay's extents) against the full build of the
// same place, byte for byte: every captured layer, a long page with nested clips and a window, and texts with
// broken numbers, each at random offsets and clips, the boxes found at one place and used at the others.
// Each text is drawn at one of five scales (Lua's, the target's: supersampled too) with F commands among its own, its
// icons on pages in every other step; the list built into is always the one before last, as the host does it.
void scroll_checks(std::vector<FixState> const& fx, std::string const& fixtures) {
    HMODULE const gdi32 = LoadLibraryA("gdi32.dll");
    auto const add = reinterpret_cast<int(WINAPI*)(LPCWSTR, DWORD, PVOID)>(reinterpret_cast<void*>(GetProcAddress(gdi32, "AddFontResourceExW")));
    if (!add || !add(to_wide(fixtures + "\\nuitest.ttf").c_str(), 0x10 /* FR_PRIVATE */, nullptr)) { fail("scroll", "cannot load nuitest.ttf"); return; }
    float const scales[][2] = {{1, 1}, {1.25f, 1.25f}, {1, 2}, {1.25f, 2.5f}, {0.5f, 0.5f}};
    constexpr int kScales = 5;
    std::map<int, FontFace> faces[kScales];
    for (int i = 0; i < kScales; ++i)
        for (int h : {2, 3}) {
            std::string why;
            if (!face_open("nui test", h == 2 ? 14 : 61, h == 2 ? 400 : 700, scales[i][0], scales[i][1], faces[i][h], why)) { fail("scroll", why); return; }
        }
    auto const f_line = [](Rng& q, int y) {
        char b[160];
        std::snprintf(b, sizeof b, "F\t%d\t%d.%d\t%d.%d\tFFE0A0%02X\t%d\t%s %d", q.p(90) ? 2 : 3, q.in(-20, 600), q.in(0, 9), y, q.in(0, 9), q.in(1, 255), q.in(0, 3),
                      q.p(50) ? "Ag|jy \303\251" : "(Some text)", y);
        return std::string(b);
    };
    std::vector<std::string> texts;
    Rng r(77);
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers) {
            texts.push_back(L.text);
            for (int k = 0; k < 4; ++k) {
                texts.push_back(mutate(r, L.text));
                for (int i = 0; i < 12; ++i) texts.back() += "\n" + f_line(r, r.in(-60, 1400));
                for (int i = 0; i < 12; ++i)
                    texts.back() += "\nI\t" + std::to_string(r.in(-20, 900)) + "\t" + std::to_string(r.in(-60, 1400)) + ".5\t" + std::to_string(r.in(8, 90)) + "\t" +
                                    std::to_string(r.in(4096, 4099)) + "\tFFFFFFFF";
            }
        }
    std::string ft;                       // the same page again and again: text in a system font, at every scale
    for (int i = 0; i < 1000; ++i) ft += (i ? "\n" : "") + f_line(r, i * 9);
    std::size_t const fpage = texts.size(), page = fpage + kScales;
    texts.insert(texts.end(), kScales, ft);
    std::string t = "W\t0\t0\t700\t9000\tA page\n";
    for (int i = 0; i < 1000; ++i) {
        char b[400];
        std::snprintf(b, sizeof b, "R\t%d\t%d.25\t%d\t%d\t%08X\nT\t%d\t%d.5\tFFE0E0E0\tline %d of the page\nC\t20\t%d\t90.5\t%d\n"
                      "H\t12\t%d\t7\tFFFFFFFF\ta cut line\nc\nG\t300\t%d\t120\t8\t0.4\tFF80FF80\n", r.in(0, 40), i * 9, r.in(50, 700), i * 9 + 7,
                      r.next() | 0xFF000000u, r.in(0, 300), i * 9, i, i * 9 + 1, i * 9 + 6, i * 9, i * 9);
        t += b;
    }
    t.pop_back();
    texts.push_back(t);
    std::size_t steps = 0, bad = 0, ran = 0, all = 0, fran = 0, fall = 0;
    std::vector<IconPlace> places;        // half of all ids on pages
    for (int id = 1; id < 65536; id += 2) places.push_back(IconPlace {id, id / 2 % (kMaxPages * kPageCells)});
    DrawList shown, b;
    for (std::size_t i = 0; i < texts.size(); ++i) {
        std::vector<Cmd> cmds;
        std::string err;
        bool const ok = ops_parse(texts[i].data(), texts[i].size(), cmds, err);
        if (i == page && !ok) fail("scroll", "the long page: " + err);
        if (!ok || cmds.empty()) continue;
        bool huge = false;
        for (Cmd const& c : cmds)
            if (c.k == 'W' && !(std::fabs(c.f[2]) <= 9000 && std::fabs(c.f[3]) <= 9000)) huge = true;
        if (huge) continue;
        std::vector<Rect> extents;
        bool const tall = i >= fpage;
        std::map<int, FontFace> const& fonts = faces[i % kScales];
        for (int k = 0; k < (tall ? 200 : 12); ++k) {
            float const y = tall ? float(r.in(-300, 9300)) : float(r.in(-60, 1400)), x = r.p(60) ? 0 : float(r.in(-50, 900));
            float const f = r.p(50) ? 0 : float(r.in(1, 15)) / 16;
            Rect const c {x, y + f, x + float(r.in(1, 900)), y + float(r.in(2, 800))};
            float const ox = float(r.in(-200, 3000)) + (r.p(50) ? 0 : 1 / 3.0f), oy = float(r.in(-200, 2000)) - c.y0;
            DrawList a;
            for (DrawList* d : {&a, &b}) {
                d->clear({c.x0 + ox, c.y0 + oy, c.x1 + ox, c.y1 + oy});
                d->ox = ox;
                d->oy = oy;
            }
            Ui ua {*g_assets, a, &fonts}, ub {*g_assets, b, &fonts};
            g_store.places = k % 2 ? &places : nullptr;
            ops_replay(ua, cmds, &g_store, nullptr);
            std::size_t const n = ops_replay(ub, cmds, &g_store, nullptr, &extents);
            if (extents.size() != cmds.size()) fail("scroll", "text " + std::to_string(i) + ": no box for every command");
            if (k == 0 && n != cmds.size()) fail("scroll", "text " + std::to_string(i) + ": the first build left commands out");
            if (i == page && k > 0) { ran += n; all += cmds.size(); }
            if (i >= fpage && i < page && k > 0) { fran += n; fall += cmds.size(); }
            ++steps;
            if ((ser_dl(a) != ser_dl(b) || a.order != b.order) && ++bad <= 5)
                fail("scroll", "text " + std::to_string(i) + " step " + std::to_string(k) + ": " + std::to_string(b.v.size() / 6) + " quads of the commands in the clip, " +
                     std::to_string(a.v.size() / 6) + " of all of them" + (a.order != b.order ? "; another drawn order" : ""));
            std::swap(shown, b);
        }
    }
    g_store.places = nullptr;
    std::printf("  scroll: %u steps, %u differ from the full build; on the long page %u%% of the commands run, on one in a system font %u%%\n",
                unsigned(steps), unsigned(bad), unsigned(all ? ran * 100 / all : 100), unsigned(fall ? fran * 100 / fall : 100));
    // an icon unknown at the first build, known at the next one
    std::vector<Cmd> cmds;
    std::string err;
    std::vector<Rect> extents;
    ops_parse(std::string("I\t10\t20\t32\t4096\tFFFFFFFF"), cmds, err);
    TextureStore none;
    DrawList before, after;
    for (DrawList* d : {&before, &after}) {
        d->clear({0, 0, 100, 100});
        Ui ui {*g_assets, *d};
        ops_replay(ui, cmds, d == &before ? &none : &g_store, nullptr, &extents);
    }
    if (!before.v.empty() || after.v.size() != 6) fail("scroll", "an icon that became known after the first build is not drawn");
    // a font that was not there when the boxes were found
    ops_parse(std::string("F\t2\t10\t20\tFFFFFFFF\t0\tA"), cmds, err);
    extents.clear();
    for (DrawList* d : {&before, &after}) {
        d->clear({0, 0, 100, 100});
        std::map<int, FontFace> const empty;
        Ui ui {*g_assets, *d, d == &before ? &empty : &faces[0]};
        ops_replay(ui, cmds, &g_store, nullptr, &extents);
    }
    if (!before.v.empty() || after.v.size() != 6) fail("scroll", "text in a font opened after the first build is not drawn");
    if (fran * 5 > fall) fail("scroll", "more than a fifth of a page in a system font is run on a step");
    if (ran * 2 > all) fail("scroll", "more than half of the long page's commands are run on a step");      // a third are its clip commands
}

void merge_checks(std::vector<FixState> const& fx) {
    int n = 0;
    std::size_t before = 0, after = 0;
    for (FixState const& st : fx)
        for (FixLayer const& L : st.layers)
            for (int k = -1; k < int(sizeof kClips / sizeof *kClips); ++k) {
                DrawList raw, rep;
                build(L, k < 0 ? nullptr : &kClips[k], raw, false);
                build(L, k < 0 ? nullptr : &kClips[k], rep, true);
                DrawList m = raw;
                merge_batches(m);
                std::string const name = st.name + "/" + std::to_string(L.id) + "/" + std::to_string(k);
                check_merge(raw, m, name);
                if (ser_dl(m) != ser_dl(rep)) fail("merge", name + ": ops_replay is not ops_draw + merge_batches");
                if (k < 0) { before += raw.batches.size(); after += m.batches.size(); }
                ++n;
            }
    std::printf("  merge: %d real layer builds checked; unclipped %u -> %u batches over %u layers\n", n, unsigned(before),
                unsigned(after), unsigned([&] { std::size_t c = 0; for (auto const& s : fx) c += s.layers.size(); return c; }()));
    Rng r(99);
    for (int i = 0; i < 3000; ++i) {
        DrawList raw;
        if (i % 2) random_merge_list(r, raw); else random_quads(r, raw, r.in(1, 200));
        if (i % 4 == 1)                                       // blocks not of DrawList::quad's shape: the general box
            for (Vtx& x : raw.v)
                if (r.p(10)) { x.x += float(r.in(-20, 20)) / 2; if (r.p(30)) x.y -= float(r.in(0, 9)); }
        DrawList m = raw;
        merge_batches(m);
        check_merge(raw, m, "random" + std::to_string(i));
    }
    // a list drawn into again after a merge, up to 5 times: each quad still knows its place in the drawn order, and
    // quads that overlap keep it
    for (int i = 0; i < 600; ++i) {
        DrawList raw, m;
        int const rounds = r.in(2, 5), span = r.in(20, 300);
        bool bad = false;
        for (int k = 0; k < rounds && !bad; ++k) {
            for (int q = r.in(1, 60); q > 0; --q) {
                int const s = r.in(0, 3);
                float const x = float(r.in(0, span)), y = float(r.in(0, span)), w = float(r.in(1, 40));
                std::uint32_t const col = 0xFF000000u + unsigned(raw.v.size());
                for (DrawList* d : {&raw, &m}) d->quad(s, 0, x, y, x + w, y + 9, 0, 0, w, 9, col);
            }
            merge_batches(m, r.p(50));
            std::size_t const n = raw.v.size() / 6;
            std::vector<uint32_t> at = m.order;
            if (at.empty()) for (std::size_t j = 0; j < n; ++j) at.push_back(uint32_t(j));
            std::vector<std::string> const rb = blocks(raw), mb = blocks(m);
            std::vector<int> pos(n, -1);
            bad = at.size() != n || mb.size() != n;
            for (std::size_t j = 0; j < n && !bad; ++j) {
                bad = at[j] >= n || pos[at[j]] >= 0 || rb[at[j]] != mb[j];
                if (!bad) pos[at[j]] = int(j);
            }
            if (bad) { fail("merge", "list " + std::to_string(i) + " drawn into and merged " + std::to_string(k + 1) + " times: its order is not the drawn one"); break; }
            for (std::size_t a = 0; a < n && !bad; ++a)
                for (std::size_t b = a + 1; b < n && !bad; ++b) {
                    QBox const p = qbox(raw.v, a), q = qbox(raw.v, b);
                    bad = p.x0 < q.x1 && q.x0 < p.x1 && p.y0 < q.y1 && q.y0 < p.y1 && pos[a] > pos[b];
                }
            if (bad) fail("merge", "list " + std::to_string(i) + " drawn into and merged again: overlapping quads swapped");
        }
    }
    // lists not made of whole quads in order are left as they are
    DrawList odd;
    odd.v.resize(9);
    odd.batches = {{0, 0, 0, 0, 6}, {1, 0, 0, 6, 3}};
    std::string const o0 = ser_dl(odd);
    merge_batches(odd);
    if (ser_dl(odd) != o0) fail("merge", "a list of partial quads was reordered");
    std::printf("  merge: 3,000 random lists checked\n");
}

void num_checks() {
    // integers: every value of up to 7 digits, through the parser, against float(atof)
    long bad = 0, n = 0;
    std::string text;
    char b[64];
    std::vector<Cmd> cmds;
    std::string err;
    auto flush = [&](std::vector<std::string> const& strs) {
        text.clear();
        // 1.2.6: in Q's texture field, the one number not clamped to +-65536 (review REND-7)
        for (std::string const& s : strs) { text += "Q\t"; text += s; text += "\t0\t0\t0\t0\t0\t0\t0\t0\tFFFFFFFF\t0\n"; }
        cmds.clear();
        if (!ops_parse(text, cmds, err) || cmds.size() != strs.size()) { fail("num", "integer batch did not parse"); return; }
        for (std::size_t i = 0; i < strs.size(); ++i) {
            float const want = float(std::atof(strs[i].c_str()));
            if (std::memcmp(&want, &cmds[i].f[0], 4) != 0) {
                if (++bad <= 5) fail("num", "\"" + strs[i] + "\" parses to a different float than atof");
            }
            ++n;
        }
    };
    std::vector<std::string> strs;
    strs.reserve(100000);
    for (long v = -9999999; v <= 9999999; ++v) {
        std::snprintf(b, sizeof b, "%ld", v);
        strs.push_back(b);
        if (strs.size() == 100000) { flush(strs); strs.clear(); }
    }
    for (char const* s : {"-0", "0", "-00", "0000000", "-0000000", "00000001", "-0000001", "007", "-0000012", "1234567", "-1234567",
                          "12345678", "-12345678", "", "-", "--1", "1-", "+1", " 1", "1 "})
        strs.push_back(s);
    flush(strs);
    std::printf("  num: %ld integer fields equal to float(atof)\n", n - bad);
    // colours: random 8-digit hex, both cases, against strtoul
    Rng r(31337);
    long cbad = 0, cn = 0;
    strs.clear();
    auto cflush = [&]() {
        text.clear();
        for (std::string const& s : strs) { text += "R\t0\t0\t1\t1\t"; text += s; text += "\n"; }
        cmds.clear();
        if (!ops_parse(text, cmds, err) || cmds.size() != strs.size()) { fail("num", "colour batch did not parse"); return; }
        for (std::size_t i = 0; i < strs.size(); ++i) {
            unsigned long const v = std::strtoul(strs[i].c_str(), nullptr, 16);
            uint32_t const want = argb(int((v >> 24) & 0xFF), int((v >> 16) & 0xFF), int((v >> 8) & 0xFF), int(v & 0xFF));
            if (want != cmds[i].col && ++cbad <= 5) fail("num", "colour \"" + strs[i] + "\" differs from strtoul");
            ++cn;
        }
        strs.clear();
    };
    static char const hx[] = "0123456789abcdefABCDEF";
    for (int i = 0; i < 2000000; ++i) {
        char s[9];
        for (int k = 0; k < 8; ++k) s[k] = hx[r.next() % 22];
        s[8] = 0;
        strs.push_back(s);
        if (strs.size() == 100000) cflush();
    }
    for (char const* s : {"00000000", "FFFFFFFF", "ffffffff", "7FFFFFFF", "80000000", "0000000g", "-0000001", "+FFFFFFF", " FFFFFFF",
                          "0x000000", "FFFFFFFFF", "FFFFFFF", ""})
        strs.push_back(s);
    cflush();
    std::printf("  num: %ld colour fields equal to strtoul\n", cn - cbad);
}

#endif

#ifndef NUI_TEST_REFERENCE
#define NUI_HAVE_REVIEW_CHECKS
// ---- nui 1.2.6: the review's fixes in the library's pure functions (check mode, before the records) --
// Tags: decode (REND-4), sig (REND-2), pic (REND-13), read (HOST-10), clamp (REND-7), title (REND-9),
// recipe (REND-8), assets (HOST-5), handles (HOST-8). Each has a NUI_FAULT_* in build_build_test.sh.
// jpeg (1.4.0) has none: its fault would be in stb_image.h itself.

std::string temp_dir() {
    char b[MAX_PATH];
    DWORD const n = GetTempPathA(MAX_PATH, b);
    char d[MAX_PATH + 64];
    std::snprintf(d, sizeof d, "%.*snui_build_check_%lu\\", int(n), b, (unsigned long)GetCurrentProcessId());
    CreateDirectoryA(d, nullptr);
    return d;
}

std::vector<unsigned char> file_bytes(std::string const& p) {
    std::vector<unsigned char> v;
    if (FILE* f = std::fopen(p.c_str(), "rb")) {
        unsigned char b[65536];
        std::size_t n;
        while ((n = std::fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n);
        std::fclose(f);
    }
    return v;
}

void decode_checks(std::string const& dir) {
    // REND-4: an error message without a ':' (the fit's "larger than 4096") must not throw
    std::string const wide = dir + "wide.png";
    pngw::save(wide, pngw::encode(5000, 16, 3, [](int, int) { return 0xFF336699u; }));
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    std::string err;
    bool ok = true, threw = false;
    try {
        ok = decode_image(wide, 0, 0, px, w, h, err);
    } catch (...) {
        threw = true;
    }
    if (threw || ok || err.find("larger than 4096") == std::string::npos)
        fail("decode", "decode_image of a 5000 px wide picture: " + std::string(threw ? "threw" : ok ? "succeeded" : err.c_str()));
    // REND-4: a re-read file of another size than the picture's is refused
    std::string const pic = dir + "pic.png";
    pngw::save(pic, pngw::encode(64, 48, 4, [](int x, int y) { return 0xFF000000u | uint32_t(x * 4) << 16 | uint32_t(y * 5); }));
    TextureStore ts;
    Picture p;
    p.path = pic;
    p.w = 64;
    p.h = 48;
    ts.pics[2] = p;
    if (!ts.picture_pixels(2, px, w, h) || w != 64 || h != 48) fail("decode", "picture_pixels of an unchanged file failed");
    pngw::save(pic, pngw::encode(32, 32, 4, [](int, int) { return 0xFFFFFFFFu; }));
    px.clear();
    if (ts.picture_pixels(2, px, w, h))
        fail("decode", "picture_pixels used a file that now decodes to " + std::to_string(w) + " x " + std::to_string(h) + ", not 64 x 48");
}

void sig_checks(std::string const& dir) {
    // REND-2: only PNG, JPEG and BMP signatures reach stb_image. A JPEG header behind a fill byte
    // (FF FF D8) passes stb's own test, but not the signature check.
    unsigned char const sof[] = {0xFF, 0xC0, 0x00, 0x0B, 0x08, 0x00, 0x10, 0x00, 0x10, 0x01, 0x01, 0x11, 0x00};
    std::vector<unsigned char> good {0xFF, 0xD8};
    good.insert(good.end(), sof, sof + sizeof sof);
    std::vector<unsigned char> fill {0xFF, 0xFF, 0xD8};
    fill.insert(fill.end(), sof, sof + sizeof sof);
    pngw::save(dir + "good.jpg", good);
    pngw::save(dir + "fill.jpg", fill);
    Picture out;
    std::string err;
    std::vector<unsigned char> bytes;
    if (!TextureStore::prepare(dir + "good.jpg", 64, 64, out, err, &bytes) || out.w != 16)
        fail("sig", "a JPEG header (FF D8 FF, SOF 16 x 16) was refused: " + err);
    err.clear();
    if (TextureStore::prepare(dir + "fill.jpg", 64, 64, out, err, &bytes))
        fail("sig", "a file starting FF FF D8 (not a JPEG signature) was accepted by tex_load");
    unsigned char const gif[] = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0};
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    if (decode_image_mem(gif, sizeof gif, 0, 0, px, w, h, err) || err.find("not a PNG") == std::string::npos)
        fail("sig", "decode_image_mem of a GIF header: " + err);
    unsigned char bmp[18] = {'B', 'M'};
    bmp[14] = 40;
    if (!image_signature_ok(bmp, sizeof bmp)) fail("sig", "a BMP header (BITMAPINFOHEADER) refused");
    bmp[14] = 41;
    if (image_signature_ok(bmp, sizeof bmp)) fail("sig", "a BMP with an unknown DIB header size accepted");
}

void jpeg_checks(std::string const& fixtures) {
    // 1.4.0: a progressive and a baseline JPEG of one picture (make_test_jpegs.py) decode to the pixels stb_image 2.30
    // gives, the same for both. 2.34 as released skips the last blocks of a progressive scan (see "nui:" in stb_image.h).
    std::uint64_t const want = 0xf8d9e5ec3c426448ull;      // nc_fnv1a64 of the RGBA bytes
    for (char const* name : {"prog.jpg", "base.jpg"}) {
        Picture out;
        std::string err;
        std::vector<unsigned char> bytes;
        std::vector<uint32_t> px;
        int w = 0, h = 0;
        if (!TextureStore::prepare(fixtures + "\\" + name, 64, 64, out, err, &bytes) ||
            !decode_image_mem(bytes.data(), bytes.size(), out.max_w, out.max_h, px, w, h, err) || w != 64 || h != 64) {
            fail("jpeg", std::string(name) + " did not decode to 64 x 64: " + err);
            continue;
        }
        std::vector<unsigned char> rgba;
        for (uint32_t c : px)
            for (int shift : {16, 8, 0, 24}) rgba.push_back((unsigned char)(c >> shift));
        std::uint64_t const got = nc_fnv1a64(rgba.data(), rgba.size());
        if (got != want) {
            char b[160];
            std::snprintf(b, sizeof b, "%s: the hash of its pixels is %08lx%08lx, not %08lx%08lx", name, (unsigned long)(got >> 32),
                          (unsigned long)(got & 0xFFFFFFFFu), (unsigned long)(want >> 32), (unsigned long)(want & 0xFFFFFFFFu));
            fail("jpeg", b);
        }
    }
}

void pic_checks() {
    // REND-13: 262,144 opaque white pixels averaged into one: 64-bit sums, still white
    std::vector<unsigned char> const png = pngw::encode(512, 512, 4, [](int, int) { return 0xFFFFFFFFu; });
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    std::string err;
    if (!decode_image_mem(png.data(), png.size(), 1, 1, px, w, h, err) || w != 1 || h != 1 || px.size() != 1) {
        fail("pic", "512 x 512 to 1 x 1 did not decode: " + err);
        return;
    }
    if (px[0] != 0xFFFFFFFFu) {
        char b[96];
        std::snprintf(b, sizeof b, "512 x 512 white fitted to 1 x 1 is %08lx, not ffffffff (a sum wrapped)", (unsigned long)px[0]);
        fail("pic", b);
    }
}

void read_checks(std::string const& dir) {
    // HOST-10: a file over 1 MiB is sized from its first MiB; the decode thread reads and hashes it
    std::string const big = dir + "big.png";
    pngw::save(big, pngw::encode(800, 500, 4, [](int x, int y) { return 0xFF000000u | uint32_t((x * 7) ^ (y * 13)); }));
    std::vector<unsigned char> const all = file_bytes(big);
    Picture out;
    std::string err;
    std::vector<unsigned char> bytes;
    if (!TextureStore::prepare(big, 64, 64, out, err, &bytes)) { fail("read", "prepare of a 1.6 MB picture: " + err); return; }
    if (!out.deferred || out.read > kReadAllBytes || out.hash != 0 || !bytes.empty() || out.w != 64 || out.h != 40) {
        char b[160];
        std::snprintf(b, sizeof b, "a %u-byte picture: deferred %d, read %u bytes here (limit %u), hash %s, %u bytes handed on, fitted %d x %d",
                      unsigned(all.size()), int(out.deferred), unsigned(out.read), unsigned(kReadAllBytes), out.hash ? "set" : "0",
                      unsigned(bytes.size()), out.w, out.h);
        fail("read", b);
    }
    std::string const small = dir + "small.png";
    pngw::save(small, pngw::encode(40, 30, 3, [](int, int) { return 0xFF808080u; }));
    std::vector<unsigned char> const sb = file_bytes(small);
    if (!TextureStore::prepare(small, 64, 64, out, err, &bytes) || out.deferred || out.hash != nc_fnv1a64(sb.data(), sb.size()) ||
        bytes.size() != sb.size())
        fail("read", "a small picture is not read and hashed whole here: " + err);
}

void clamp_checks() {
    // REND-7: sizes and coordinates from Lua kept in range, inf / NaN dropped
    std::string const text = "W\t0\t0\t1e10\t1e10\tx\nR\tinf\tnan\t-1e9\t5\tFFFFFFFF\nI\t0\t0\t1e9\t70000\tFFFFFFFF\n"
                             "G\t0\t0\t-5\t1e30\t0.5\tFFFFFFFF\nQ\t3\t0\t0\t10\t10\t0\t0\t1\t1\tFFFFFFFF\t1";
    std::vector<Cmd> c;
    std::string err;
    if (!ops_parse(text, c, err) || c.size() != 5) { fail("clamp", "parse: " + err); return; }
    bool const ok = c[0].f[2] == 16384.0f && c[0].f[3] == 16384.0f && c[1].f[0] == 0.0f && c[1].f[1] == 0.0f &&
                    c[1].f[2] == -65536.0f && c[1].f[3] == 5.0f && c[2].f[2] == 16384.0f && c[2].f[3] == 65536.0f &&
                    c[3].f[2] == 0.0f && c[3].f[3] == 16384.0f && c[4].f[0] == 3.0f && c[4].f[3] == 10.0f;
    if (!ok) {
        char b[200];
        std::snprintf(b, sizeof b, "W %g x %g, R %g %g %g %g, I size %g id %g, G %g x %g, Q tex %g", c[0].f[2], c[0].f[3], c[1].f[0],
                      c[1].f[1], c[1].f[2], c[1].f[3], c[2].f[2], c[2].f[3], c[3].f[2], c[3].f[3], c[4].f[0]);
        fail("clamp", std::string("numbers not clamped: ") + b);
        return;
    }
    DrawList dl;
    Ui ui {*g_assets, dl};
    ops_replay(ui, c, &g_store, nullptr);
    if (dl.v.size() > 6u * 40000u) fail("clamp", "a clamped 16384 x 16384 window made " + std::to_string(dl.v.size() / 6) + " quads");
}

void title_checks() {
    // REND-9: no title font (or an 'M' of no height): nothing drawn, width 0, never px / 0
    if (!g_assets->title_ok()) { fail("title", "the game's title font did not load"); return; }
    Assets none = *g_assets;
    none.have_title = false;
    Assets flat = *g_assets;
    flat.title['M' - 0x20].lh = 0;
    for (Assets const* a : {&none, &flat}) {
        DrawList dl;
        Ui ui {*a, dl};
        float const w = ui.title_width("Three Paths", 9) + ui.title_text(10, 10, "Three Paths", 9, 0xFFFFFFFFu);
        bool finite = w - w == 0.0f;
        for (Vtx const& v : dl.v) finite = finite && v.x - v.x == 0.0f && v.y - v.y == 0.0f;
        if (!finite || w != 0.0f || !dl.v.empty())
            fail("title", std::string(a == &none ? "no title font" : "an 'M' of no height") + ": width " + std::to_string(w) + ", " +
                              std::to_string(dl.v.size() / 6) + " quads" + (finite ? "" : ", inf or NaN"));
    }
    DrawList dl;
    Ui ui {*g_assets, dl};
    if (!(ui.title_width("Three Paths", 9) > 0)) fail("title", "the real title font measures nothing");
}

// the DAT a file id names (VTABLE / FTABLE), as assets.cpp reads it
std::string dat_of(std::string const& ffxi, unsigned fid) {
    std::vector<unsigned char> const vt = file_bytes(ffxi + "VTABLE.DAT"), ft = file_bytes(ffxi + "FTABLE.DAT");
    if (fid >= vt.size() || fid * 2 + 1 >= ft.size() || vt[fid] != 1) return {};
    unsigned const e = ft[fid * 2] | (ft[fid * 2 + 1] << 8);
    char p[64];
    std::snprintf(p, sizeof p, "ROM\\%u\\%u.DAT", e >> 7, e & 0x7F);
    return ffxi + p;
}

void recipe_checks(std::string const& install, std::string const& dir) {
    // REND-8: frame_recipe_ok wants sprites 0-8 (and 9 when present) each with a quad
    std::vector<std::vector<SpriteQuad>> f = g_assets->frame;
    if (!frame_recipe_ok(f)) fail("recipe", "the game's own win00 recipe is refused");
    f[3].clear();
    if (frame_recipe_ok(f)) fail("recipe", "a recipe whose sprite 3 has no quad is accepted (Ui::window reads F[3][0])");
    f = g_assets->frame;
    f.resize(8);
    if (frame_recipe_ok(f)) fail("recipe", "a recipe of 8 sprites is accepted");
    // REND-8: the recipe is the sprite sheet named 'menu    win00', not the DAT's last one. A copy of
    // window type 6's DAT with another sheet appended (ten sprites, no quads) must still load win00.
    std::string const src = dat_of(install, 19);
    std::vector<unsigned char> dat = file_bytes(src);
    if (src.empty() || dat.empty()) { fail("recipe", "cannot read window type 6's DAT"); return; }
    std::size_t end = 0;
    while (end + 16 <= dat.size()) {
        uint32_t info;
        std::memcpy(&info, &dat[end + 4], 4);
        std::size_t const len = ((info >> 7) & 0x7FFFF) * 16;
        if (len < 16 || end + len > dat.size()) break;
        end += len;
    }
    dat.resize(end);
    std::vector<unsigned char> sheet(48, 0);
    std::memcpy(&sheet[0], "junk", 4);
    uint32_t const info = 0x31u | (uint32_t(sheet.size() / 16) << 7);
    std::memcpy(&sheet[4], &info, 4);
    std::memcpy(&sheet[16], "menu    junk    ", 16);
    sheet[32] = 0;                        // no textures
    sheet[33] = 10;                       // ten sprites
    dat.insert(dat.end(), sheet.begin(), sheet.end());   // each of the ten has no quad (zero bytes)
    std::string const inst = dir + "install\\";
    CreateDirectoryA(inst.c_str(), nullptr);
    CreateDirectoryA((inst + "ROM").c_str(), nullptr);
    CreateDirectoryA((inst + "ROM\\0").c_str(), nullptr);
    std::vector<unsigned char> vt(20, 0), ft(40, 0);
    vt[19] = 1;
    ft[38] = 19;                          // ROM\0\19.DAT
    pngw::save(inst + "VTABLE.DAT", vt);
    pngw::save(inst + "FTABLE.DAT", ft);
    pngw::save(inst + "ROM\\0\\19.DAT", dat);
    Assets a;
    a.load(inst, 6, 39542, false);       // no menu DAT or FFXiMain.dll here: only the window part matters
    bool const same = a.frame.size() == g_assets->frame.size() && !a.frame.empty() && a.frame[0].size() == g_assets->frame[0].size();
    if (!a.have_window || !same)
        fail("recipe", "with another sprite sheet after win00: have_window " + std::to_string(int(a.have_window)) + ", " +
                           std::to_string(a.frame.size()) + " sprites, the first with " +
                           std::to_string(a.frame.empty() ? 0 : a.frame[0].size()) + " quads (win00's: " +
                           std::to_string(g_assets->frame[0].size()) + ")");
}

void assets_checks(std::string const& install) {
    // HOST-5: FFXiMain.dll is read once per install for the moji widths
    long const n0 = assets_dll_reads();
    Assets a;
    a.load(install, 3, 39542, false);
    long const reads = assets_dll_reads() - n0;
    if (reads != 0) fail("assets", "a second load read FFXiMain.dll again (" + std::to_string(reads) + " reads)");
    if (std::memcmp(a.widths, g_assets->widths, 96) != 0 || a.widths_from_game != g_assets->widths_from_game)
        fail("assets", "the cached widths differ from the first load's");
    if (!g_assets->widths_from_game) fail("assets", "the widths did not come from FFXiMain.dll");
    // the client's own font: its flat capitals fill rows 3 to 13 (this load had no pixels)
    if (a.base != 14) fail("assets", "the text font's baseline is " + std::to_string(a.base) + ", not 14");
}

namespace fmt_fix { bool wwrite(std::string const& p, std::vector<unsigned char> const& b); }      // below
namespace hd_fix {
bool mkdirs(std::string const& p);
void rm_tree(std::string const& dir);
}  // namespace hd_fix

void handles_checks() {
    // HOST-8: stop() (TextureStore::clear) never hands out a handle again
    TextureStore ts;
    ts.next = 7;
    ts.clear();
    if (ts.next != 7) fail("handles", "clear() restarted texture handles at " + std::to_string(ts.next) + " (old handles alias new pictures)");
    // an icon DAT that cannot be opened now: no answer that lasts. Asked again after kDatRetryMs, or at once after clear()
    using namespace hd_fix;
    std::string const dir = temp_dir() + "icons\\", dat = dir + "ROM\\118\\107.DAT";
    std::vector<unsigned char> const file(0x2BD + 0x1400 * 3);
    mkdirs(dir + "ROM\\118\\");
    for (int by_time = 0; by_time < 2; ++by_time) {
        DeleteFileW(to_wide(dat).c_str());
        TextureStore s;
        s.ffxi = dir;
        bool unsure = false;
        if (s.icon_in_dat(0x1001, &unsure) || !unsure) fail("handles", "an icon DAT that is not there: exists, or is not unsure");
        if (s.icon_exists(0x1001, nullptr) || !s.icons.empty()) fail("handles", "an icon of a DAT that cannot be opened is remembered");
        if (s.icon_in_dat(0x0E10, &unsure) || !unsure || s.icon_in_dat(0x7F00, &unsure) || unsure) fail("handles", "an id outside every DAT is unsure, or one inside is not");
        if (!fmt_fix::wwrite(dat, file)) { fail("handles", "cannot write " + dat); return; }
        if (s.icon_exists(0x1001, nullptr)) fail("handles", "a DAT is opened again at once: one try for every icon of a layer");
        if (by_time) Sleep(TextureStore::kDatRetryMs + 50);
        else s.clear();
        s.ffxi = dir;
        if (!s.icon_exists(0x1001, nullptr) || !s.icon_exists(0x1002, nullptr) || s.icon_exists(0x1003, nullptr))
            fail("handles", std::string("the DAT opens again ") + (by_time ? "a second later" : "after clear()") + ": its icons are still not there, or one too many is");
    }
    rm_tree(dir);
}

// The table of icon cells (pages.hpp), as the host drives it, against the rules a layer relies on: random layers
// come, change and go, pages are lost and given back, and cuts arrive late, out of order or for an icon that has
// left. After every step each drawn cell must be the icon its layer was built with.
void pages_checks() {
    // 1. the edge around a cell: a sample outside the icon reads its nearest edge texel, as CLAMP does
    uint32_t icon[kIconCell * kIconCell], cell[kCellPx * kCellPx];
    for (int i = 0; i < kIconCell * kIconCell; ++i) icon[i] = 0xFF000000u + std::uint32_t(i);
    cell_pixels(icon, cell);
    int off = 0;
    for (int y = 0; y < kCellPx; ++y)
        for (int x = 0; x < kCellPx; ++x)
            off += cell[y * kCellPx + x] !=
                   icon[std::min(std::max(y - 1, 0), kIconCell - 1) * kIconCell + std::min(std::max(x - 1, 0), kIconCell - 1)];
    if (off) fail("pages", std::to_string(off) + " px of a cell are not the icon's nearest texel");
    for (int c = 0; c < kAllCells; ++c)
        if (cell_x(c) + kCellPx > kPagePx || cell_y(c) + kCellPx > kPagePx) fail("pages", "cell " + std::to_string(c) + " leaves its page");

    // 2. random runs. shown: what the page's texture has in each cell (0 nothing), as the host's draw_pages fills it
    Rng r(77);
    long steps = 0, over = 0, reused = 0, stale = 0;
    for (int run = 0; run < 24; ++run) {
        IconPages P;
        std::vector<IconPlace> layer[4];
        std::vector<IconJob> jobs;
        std::vector<int> shown(std::size_t(kAllCells), 0);
        std::uint64_t next_job = 0;
        std::uint32_t now = 1000;
        int const span = run % 3 == 0 ? 700 : run % 3 == 1 ? 2600 : 6000;
        for (int step = 0; step < 120; ++step, ++steps) {
            now += std::uint32_t(r.in(0, 3000));
            int const l = r.in(0, 3), what = r.in(0, 9);
            if (what < 7) {                                    // a layer sent (or, one in seven, removed)
                std::set<int> ids;
                int const first = r.in(1, span), n = what == 0 ? 0 : r.in(1, run % 3 == 2 ? 900 : 260);
                for (int i = 0; i < n; ++i) ids.insert(r.p(80) ? first + i : r.in(1, span));
                P.close_gone();
                PagePlan plan;
                P.plan(std::vector<int>(ids.begin(), ids.end()), plan);
                if (plan.places.size() + plan.over.size() != ids.size()) fail("pages", "a plan lost an icon");
                std::set<int> cells;
                for (IconPlace const& p : plan.places) {
                    if (!ids.count(p.id) || !cells.insert(p.cell).second) fail("pages", "two icons of one layer in cell " + std::to_string(p.cell));
                }
                if (!plan.over.empty()) {                      // only when nothing is left to take
                    ++over;
                    std::set<int> used = cells;
                    for (auto const& o : layer) for (IconPlace const& p : o) used.insert(p.cell);
                    if (int(used.size()) != kAllCells) fail("pages", "an icon has no cell and " + std::to_string(kAllCells - int(used.size())) + " are not drawn");
                }
                for (IconPlace const& f : plan.fresh) {
                    reused += shown[std::size_t(f.cell)] != 0;
                    for (int o = 0; o < 4; ++o)
                        for (IconPlace const& p : layer[o])
                            if (p.cell == f.cell) fail("pages", "cell " + std::to_string(f.cell) + " taken while a layer draws it");
                }
                std::vector<std::uint64_t> cancel;
                std::vector<IconJob> need;
                need.reserve(plan.places.size());
                cancel.reserve(plan.fresh.size());
                auto const* const d0 = need.data();
                auto const* const d1 = cancel.data();
                P.commit(plan, layer[l], now, next_job, need, cancel);
                if (need.data() != d0 || cancel.data() != d1) fail("pages", "commit() allocated");
                layer[l] = plan.places;
                jobs.insert(jobs.end(), need.begin(), need.end());     // the cancelled ones too: they may be in progress
            } else if (what == 7) {                            // a device change
                for (int i = 0; i < kMaxPages; ++i) P.lost(i);
                std::fill(shown.begin(), shown.end(), 0);
                std::vector<IconJob> need;
                P.wanted(need, next_job);
                jobs.insert(jobs.end(), need.begin(), need.end());
            }
            for (int i = 0; i < kMaxPages; ++i)                // the draw: idle pages, clears, some cuts, fills
                if (P.idle(i, now)) {
                    if (P.page[i].drawn) fail("pages", "a drawn page is given back");
                    P.give_back(i);
                    std::fill(shown.begin() + i * kPageCells, shown.begin() + (i + 1) * kPageCells, 0);
                }
            for (int c = 0; c < kAllCells; ++c)
                if (P.cells[std::size_t(c)].clear) { shown[std::size_t(c)] = 0; P.cells[std::size_t(c)].clear = false; }
            bool const last = step == 119;
            for (std::size_t k = last ? jobs.size() : std::size_t(r.in(0, 300)); k > 0 && !jobs.empty(); --k) {
                std::size_t const at = std::size_t(r.in(0, int(jobs.size()) - 1));
                IconJob const j = jobs[at];
                jobs[at] = jobs.back();
                jobs.pop_back();
                std::vector<uint32_t> px(std::size_t(kIconCell) * kIconCell, std::uint32_t(j.item));
                stale += !P.arrived(j.cell, j.id, true, px);
            }
            for (int c = 0; c < kAllCells; ++c) {
                IconPages::Cell& k = P.cells[std::size_t(c)];
                if (k.state == IconPages::kReady) { shown[std::size_t(c)] = int(k.px[0]); k.state = IconPages::kFilled; k.px.clear(); }
            }
            std::set<int> drawn;
            for (auto const& o : layer)
                for (IconPlace const& p : o) {
                    drawn.insert(p.cell);
                    int const s = shown[std::size_t(p.cell)];
                    if (P.cells[std::size_t(p.cell)].id != p.id) fail("pages", "a layer's cell went to another icon");
                    if (s != p.id && (s != 0 || last)) fail("pages", "icon " + std::to_string(p.id) + " shows icon " + std::to_string(s) + " (0 none)");
                }
            if (int(drawn.size()) != P.drawn) fail("pages", "drawn cells " + std::to_string(P.drawn) + ", layers draw " + std::to_string(drawn.size()));
        }
        for (auto& o : layer) {
            std::vector<IconJob> need;
            std::vector<std::uint64_t> cancel;
            P.commit(PagePlan(), o, now, next_job, need, cancel);
        }
        for (int i = 0; i < kMaxPages; ++i)
            if (P.idle(i, now + kPageIdleMs)) P.give_back(i);
        if (P.live() != 0) fail("pages", std::to_string(P.live()) + " pages kept with nothing drawn");
    }
    if (over == 0 || reused == 0 || stale == 0) fail("pages", "the runs never reached a full table, a reused cell or a late cut");
    std::printf("  pages: %ld steps, %ld cells reused, %ld late cuts dropped, %ld layers over the last cell\n", steps, reused, stale, over);
}

// ---- 1.2.10: every texture format the game's own loader takes (ffxi-chronicle issue 10) --------
// This install stores the window art and the gauge as DXT1 and the fonts as DXT3, and before 1.2.10
// those two were all nui decoded. A client that keeps them in any of the other formats the game
// itself takes (Render_CreateTextureFromDat, FFXiMain 0x10039e50: DXT1 to DXT5, or uncompressed at
// 4, 8, 16, 24 or 32 bits) loaded none of them, so the module refused to start and drew nothing at
// all. Here window type 6's art and a stand-in menu DAT are written in each of those formats and
// read back: every piece must load and every pixel must come out as it went in.
namespace fmt_fix {

// 4 x 4 blocks of one of 16 colours, so one DXT block holds a block of the pattern exactly. The
// channels are kept as their own 5 and 6 bit codes, so a colour survives DXT's 5-6-5 and
// A1R5G5B5's 5-5-5 untouched and the expected image is the pattern itself: nothing is decoded twice.
struct PatCol { int r5, g5, g6, b5; };
PatCol pat_codes(int i) {
    int const j = (i * 11 + 3) % 16, k = (i * 5 + 9) % 16;
    return {i * 2, j * 2, j * 4, k * 2};
}
int pat_index(int x, int y) { return ((x / 4) * 7 + (y / 4) * 5) % 16; }
std::uint32_t pat_color(int i, bool dxt) {
    PatCol const c = pat_codes(i);
    std::uint32_t const r = std::uint32_t(c.r5 * 255 / 31), b = std::uint32_t(c.b5 * 255 / 31);
    std::uint32_t const g = dxt ? std::uint32_t(c.g6 * 255 / 63) : std::uint32_t(c.g5 * 255 / 31);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}
std::uint32_t pat(int x, int y, bool dxt) { return pat_color(pat_index(x, y), dxt); }

// The bytes after the 44 byte texture header for a w x h image of the pattern. With a fourcc: the
// 8 bytes nui skips, then one block per 4 x 4 cell, colour 0 holding that cell's colour and every
// index 0 (DXT3 every alpha nibble opaque, DXT5 alpha 0 opaque and every index 0). Otherwise `bits`
// is the depth, the palette comes first for 4 and 8, and the rows run bottom to top.
std::vector<unsigned char> encode(int w, int h, unsigned bits, std::uint32_t fourcc) {
    std::vector<unsigned char> d;
    if (fourcc) {
        d.assign(8, 0);
        bool const a4 = fourcc == 0x44585432 || fourcc == 0x44585433;
        bool const a8 = fourcc == 0x44585434 || fourcc == 0x44585435;
        for (int by = 0; by < h / 4; ++by)
            for (int bx = 0; bx < w / 4; ++bx) {
                PatCol const c = pat_codes(pat_index(bx * 4, by * 4));
                unsigned const v = unsigned(c.r5 << 11 | c.g6 << 5 | c.b5);
                unsigned char blk[16] = {};
                int n = 0;
                if (a4) { for (int i = 0; i < 8; ++i) blk[i] = 0xFF; n = 8; }
                else if (a8) { blk[0] = 0xFF; n = 8; }
                blk[n] = static_cast<unsigned char>(v & 0xFF);
                blk[n + 1] = static_cast<unsigned char>(v >> 8);
                d.insert(d.end(), blk, blk + n + 8);
            }
        return d;
    }
    std::size_t const pal = bits == 4 ? 64 : bits == 8 ? 1024 : 0;
    d.assign(pal + std::size_t(w) * std::size_t(h) * bits / 8, 0);
    for (int i = 0; i < int(pal / 4); ++i) {
        std::uint32_t const c = pat_color(i % 16, false);
        d[std::size_t(i) * 4 + 0] = static_cast<unsigned char>(c & 0xFF);            // B
        d[std::size_t(i) * 4 + 1] = static_cast<unsigned char>((c >> 8) & 0xFF);     // G
        d[std::size_t(i) * 4 + 2] = static_cast<unsigned char>((c >> 16) & 0xFF);    // R
        d[std::size_t(i) * 4 + 3] = 0x80;                                            // the client's opaque
    }
    unsigned char* p = d.data() + pal;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            std::size_t const q = std::size_t(h - 1 - y) * std::size_t(w) + std::size_t(x);
            int const i = pat_index(x, y);
            PatCol const c = pat_codes(i);
            std::uint32_t const col = pat_color(i, false);
            if (bits == 4) p[q / 2] = static_cast<unsigned char>(p[q / 2] | (i << ((q & 1) ? 0 : 4)));
            else if (bits == 8) p[q] = static_cast<unsigned char>(i);
            else if (bits == 16) {
                unsigned const v = 0x8000u | unsigned(c.r5 << 10 | c.g5 << 5 | c.b5);
                p[q * 2] = static_cast<unsigned char>(v & 0xFF);
                p[q * 2 + 1] = static_cast<unsigned char>(v >> 8);
            } else {
                std::size_t const n = bits / 8;
                p[q * n + 0] = static_cast<unsigned char>(col & 0xFF);
                p[q * n + 1] = static_cast<unsigned char>((col >> 8) & 0xFF);
                p[q * n + 2] = static_cast<unsigned char>((col >> 16) & 0xFF);
                if (n == 4) p[q * n + 3] = 0x80;
            }
        }
    return d;
}

void put32(std::vector<unsigned char>& v, std::size_t at, std::uint32_t x) { std::memcpy(&v[at], &x, 4); }

// one 0x20 texture chunk: the 16 byte chunk header, a flag byte, the 16 byte name, the 44 byte
// texture header (width at +4, height at +8, depth at +14, fourcc at +40), then the payload
std::vector<unsigned char> tex_chunk(char const* name16, int w, int h, unsigned bits, std::uint32_t fourcc) {
    std::vector<unsigned char> const payload = encode(w, h, bits, fourcc);
    std::vector<unsigned char> c((77 + payload.size() + 15) / 16 * 16, 0);
    put32(c, 4, 0x20u | (std::uint32_t(c.size() / 16) << 7));
    c[16] = 0xA1;
    std::memcpy(&c[17], name16, 16);
    put32(c, 33 + 4, std::uint32_t(w));
    put32(c, 33 + 8, std::uint32_t(h));
    c[33 + 14] = static_cast<unsigned char>(bits & 0xFF);
    c[33 + 15] = static_cast<unsigned char>(bits >> 8);
    put32(c, 33 + 40, fourcc);
    std::memcpy(&c[77], payload.data(), payload.size());
    return c;
}

bool wmkdir(std::string const& p) {
    return CreateDirectoryW(to_wide(p).c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}
bool wwrite(std::string const& p, std::vector<unsigned char> const& b) {
    HANDLE const f = CreateFileW(to_wide(p).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool const ok = b.empty() || (WriteFile(f, b.data(), DWORD(b.size()), &n, nullptr) != 0 && n == b.size());
    CloseHandle(f);
    return ok;
}

// A fixture install under `inst` (ends with a backslash, may be UTF-8): VTABLE / FTABLE, window
// type 6's DAT (the install's own win00 recipe behind the four re-encoded pieces) and a stand-in
// menu DAT holding moji and the gauge. No FFXiMain.dll: the widths fall back, which is not what is
// under test here.
bool make_install(std::string const& inst, std::vector<unsigned char> const& win00, unsigned bits,
                  std::uint32_t fourcc, bool with_window) {
    if (!wmkdir(inst) || !wmkdir(inst + "ROM") || !wmkdir(inst + "ROM\\0") || !wmkdir(inst + "ROM\\119")) return false;
    std::vector<unsigned char> vt(39543, 0), ft(79086, 0);
    vt[19] = 1;
    ft[38] = 19;                                        // ROM\0\19.DAT
    vt[39542] = 1;
    unsigned const e = (119u << 7) | 51u;               // ROM\119\51.DAT
    ft[39542 * 2] = static_cast<unsigned char>(e & 0xFF);
    ft[39542 * 2 + 1] = static_cast<unsigned char>(e >> 8);
    if (!wwrite(inst + "VTABLE.DAT", vt) || !wwrite(inst + "FTABLE.DAT", ft)) return false;
    if (with_window) {
        std::vector<unsigned char> win;
        for (char const* nm : {"menu    newtex  ", "menu    hfr1    ", "menu    vfr1    ", "menu    corner  "}) {
            int const s = std::strstr(nm, "newtex") ? 128 : 32;
            std::vector<unsigned char> const c = tex_chunk(nm, s, s, bits, fourcc);
            win.insert(win.end(), c.begin(), c.end());
        }
        win.insert(win.end(), win00.begin(), win00.end());
        if (!wwrite(inst + "ROM\\0\\19.DAT", win)) return false;
    }
    std::vector<unsigned char> menu = tex_chunk("font    moji    ", 1024, 32, bits, fourcc);
    std::vector<unsigned char> const g = tex_chunk("menu    gauge   ", 64, 64, bits, fourcc);
    menu.insert(menu.end(), g.begin(), g.end());
    return wwrite(inst + "ROM\\119\\51.DAT", menu);
}

// the install's own 'menu    win00' chunk, so the recipe behind the fixture art is the real one
std::vector<unsigned char> win00_chunk(std::string const& install) {
    std::vector<unsigned char> const dat = file_bytes(dat_of(install, 19));
    std::size_t off = 0;
    while (off + 32 <= dat.size()) {
        std::uint32_t info;
        std::memcpy(&info, &dat[off + 4], 4);
        std::size_t const len = ((info >> 7) & 0x7FFFF) * 16;
        if (len < 16 || off + len > dat.size()) break;
        if ((info & 0x7F) == 0x31 && std::memcmp(&dat[off + 16], "menu    win00   ", 16) == 0)
            return std::vector<unsigned char>(dat.begin() + off, dat.begin() + off + len);
        off += len;
    }
    return {};
}

int wrong(std::vector<std::uint32_t> const& atlas, int ax, int ay, int w, int h, bool dxt) {
    if (atlas.size() < std::size_t(kAtlasW) * kAtlasH) return w * h;
    int bad = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (atlas[std::size_t(ay + y) * kAtlasW + ax + x] != pat(x, y, dxt)) ++bad;
    return bad;
}

}  // namespace fmt_fix

void format_checks(std::string const& install, std::string const& dir) {
    using namespace fmt_fix;
    std::vector<unsigned char> const win00 = win00_chunk(install);
    if (win00.empty()) { fail("fmt", "cannot find the win00 recipe in window type 6's DAT"); return; }
    struct Case { char const* name; unsigned bits; std::uint32_t fourcc; };
    static Case const kCases[] = {
        {"DXT1", 0, 0x44585431}, {"DXT2", 0, 0x44585432}, {"DXT3", 0, 0x44585433},
        {"DXT4", 0, 0x44585434}, {"DXT5", 0, 0x44585435},
        {"4 bit", 4, 0}, {"8 bit", 8, 0}, {"16 bit", 16, 0}, {"24 bit", 24, 0}, {"32 bit", 32, 0},
    };
    int n = 0;
    for (Case const& c : kCases) {
        std::string const inst = dir + "fmt" + std::to_string(n++) + "\\";
        if (!make_install(inst, win00, c.bits, c.fourcc, true)) {
            fail("fmt", std::string(c.name) + ": cannot write the fixture install");
            continue;
        }
        Assets a;
        bool const ok = a.load(inst, 6, 39542, true);
        if (!ok || !a.have_window || !a.have_moji || !a.have_gauge) {
            fail("fmt", std::string(c.name) + ": " + a.log);
            continue;
        }
        bool const dxt = c.fourcc != 0;
        int const bad = wrong(a.atlas, kBodyX, kBodyY, 128, 128, dxt) + wrong(a.atlas, kHfrX, kHfrY, 32, 32, dxt) +
                        wrong(a.atlas, kVfrX, kVfrY, 32, 32, dxt) + wrong(a.atlas, kCornerX, kCornerY, 32, 32, dxt) +
                        wrong(a.atlas, kGaugeX, kGaugeY, 64, 64, dxt) + wrong(a.atlas, kMojiX, kMojiY, 1024, 32, dxt);
        if (bad) fail("fmt", std::string(c.name) + ": " + std::to_string(bad) + " pixels differ from the pattern written");
    }
    // Without the window art the module still loads, and the log says which file it could not read:
    // a plain frame is drawn instead (ui.cpp), where before 1.2.10 nothing at all was.
    std::string const bare = dir + "fmt_nowin\\";
    if (!make_install(bare, win00, 32, 0, false)) {
        fail("fmt", "cannot write the window-less fixture install");
    } else {
        Assets a;
        bool const ok = a.load(bare, 6, 39542, true);
        if (!ok || a.have_window)
            fail("fmt", "without the window DAT: load " + std::to_string(int(ok)) + ", have_window " +
                            std::to_string(int(a.have_window)));
        else if (a.log.find("19.DAT") == std::string::npos || a.log.find(bare) == std::string::npos)
            fail("fmt", "a missing window DAT is not named in the log: " + a.log);
    }
    // A header claiming a size the file cannot hold is refused, not decoded: 128 x 0x2000000 at
    // 32 bits wraps a 32-bit byte count to 0, so without the size bound the check passes and the
    // decode runs off the end of the DAT. make_install writes newtex first, so its texture header
    // is at 0x21 and the height at 0x21 + 8.
    std::string const bad = dir + "fmt_badsize\\";
    if (!make_install(bad, win00, 32, 0, true)) {
        fail("fmt", "cannot write the bad-size fixture install");
    } else {
        std::vector<unsigned char> dat = file_bytes(bad + "ROM\\0\\19.DAT");
        if (dat.size() < 0x30) {
            fail("fmt", "the bad-size fixture's window DAT is empty");
        } else {
            put32(dat, 0x21 + 8, 0x2000000u);
            wwrite(bad + "ROM\\0\\19.DAT", dat);
            Assets a;
            a.load(bad, 6, 39542, true);
            if (a.have_window || a.log.find("size 128x33554432") == std::string::npos)
                fail("fmt", "a header claiming 128x33554432 was not refused by its size: " + a.log);
        }
    }
    // A folder the system ANSI codepage cannot spell: every file nui opens is opened wide, so the
    // install still reads. Before 1.2.10 each went through the ANSI CRT and read nothing at all.
    std::string const wide = dir + "fmt-\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88-\xce\xa9\\";
    if (!make_install(wide, win00, 32, 0, true)) {
        fail("fmt", "cannot write a fixture install under a non-ANSI folder");
        return;
    }
    Assets a;
    if (!a.load(wide, 6, 39542, true) || !a.have_window || !a.have_moji || !a.have_gauge)
        fail("fmt", "an install under a non-ANSI folder: " + a.log);
    else if (wrong(a.atlas, kBodyX, kBodyY, 128, 128, false))
        fail("fmt", "an install under a non-ANSI folder decoded differently");
}

// ---- 1.3.1: an HD texture pack's art (nui pull request 1) ---------------------------------------
// A pack stores the UI art at 2, 4 or 8 times the game's size; before 1.3.1 such a texture was refused
// ('newtex 512x512 not 128x128') and the window drew a plain frame, a flat bar and no titles. Here this
// install's own art is enlarged into a copy of the install: a DXT texture inside its blocks (each new
// block takes the colours of the one block its texels come from and each texel its source texel's
// indices, so it decodes to the game's texels exactly), an uncompressed one texel by texel. The two
// sprite sheets are scaled with their art or left alone. Each copy must load to exactly what this
// install loads to: the atlas texel for texel, the frame recipe in the game's texels, the glyphs, the
// widths and the log, in all eight window types at every scale, decoded, and measured only in type 6.
// The game's own win00 lets its rules run past their textures (80 x 5 on a 32 x 32 hfr1), so the
// sheet left alone is the case a decision on every axis gets wrong (NUI_FAULT_HD_BOTH_AXES); the
// stock extents on the axes that decide are asserted for all eight types and the menu DAT. A real
// pack's shape: newtex alone at 4x, the rest at the game's size, the sheet left alone (and the same
// with newtex's rectangles scaled). A texture at 3 times is refused by its size, one scaled more in
// height than in width by its size, and an HD texture cut short by its bytes. Two shapes the rule
// cannot classify are named in the log: a whole sheet scaled while only newtex was enlarged, and a
// sheet scaled by half its textures' scale. The time of a stock and an 8x load is printed: the render thread's
// fallback (create_atlas_body) runs the same load.
//
//   test_build hdinstall <install> <out dir> [scale]
// writes the copy at that scale (default 8) with the five item DATs test_render's icons come from, so
// build_render_test.sh can be pointed at it (NUI_FFXI_DIR): its frames and goldens must equal the
// stock run's.
namespace hd_fix {

using Bytes = std::vector<unsigned char>;

std::uint32_t rd32(Bytes const& b, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, &b[at], 4);
    return v;
}

// every chunk of a DAT, as bytes; whatever follows the last whole chunk is kept as `tail`
std::vector<Bytes> chunks_of(Bytes const& dat, Bytes& tail) {
    std::vector<Bytes> out;
    std::size_t off = 0;
    while (off + 16 <= dat.size()) {
        std::size_t const len = ((rd32(dat, off + 4) >> 7) & 0x7FFFF) * 16;
        if (len < 16 || off + len > dat.size()) break;
        out.emplace_back(dat.begin() + std::ptrdiff_t(off), dat.begin() + std::ptrdiff_t(off + len));
        off += len;
    }
    tail.assign(dat.begin() + std::ptrdiff_t(off), dat.end());
    return out;
}

bool name_at(Bytes const& c, std::size_t at, char const* name16) {
    return at + 16 <= c.size() && std::memcmp(&c[at], name16, 16) == 0;
}

// the 2-bit colour index (and the alpha, by format) of texel j (0-15) of a DXT block, read and written
unsigned get_bits(unsigned char const* b, int bit, int n) {
    unsigned v = 0;
    for (int i = 0; i < n; ++i) v |= unsigned((b[(bit + i) / 8] >> ((bit + i) % 8)) & 1) << i;
    return v;
}
void set_bits(unsigned char* b, int bit, int n, unsigned v) {
    for (int i = 0; i < n; ++i) {
        unsigned char const m = static_cast<unsigned char>(1u << ((bit + i) % 8));
        if ((v >> i) & 1u) b[(bit + i) / 8] = static_cast<unsigned char>(b[(bit + i) / 8] | m);
        else b[(bit + i) / 8] = static_cast<unsigned char>(b[(bit + i) / 8] & ~m);
    }
}

// A 0x20 chunk's texture at s times its size into `out` (sy > 0: that many times its height instead),
// its top `keep` rows only (0: all of them; the moji is 2048 rows tall and nui reads 32, and a whole
// DXT3 one at 2x no longer fits in a chunk). `cut` (> 0): only that many pixel bytes, as a DAT cut
// short holds them. The texture header is at chunk + 0x21: width +4, height +8, depth +14, fourcc
// +40, then DXT's 8 skipped bytes or the palette.
bool enlarge_chunk(Bytes const& c, int s, int keep, std::size_t cut, Bytes& out, std::string& why, int sy = 0) {
    std::size_t const h = 0x21;
    if (c.size() < h + 52) { why = "texture chunk too short"; return false; }
    std::int32_t w = 0, hh = 0;
    std::memcpy(&w, &c[h + 4], 4);
    std::memcpy(&hh, &c[h + 8], 4);
    unsigned const bits = c[h + 14] | (c[h + 15] << 8);
    std::uint32_t const fourcc = rd32(c, h + 40);
    bool const dxt = fourcc >= 0x44585431 && fourcc <= 0x44585435;
    if (w <= 0 || hh <= 0 || w % 4 || hh % 4) { why = "texture size " + std::to_string(w) + "x" + std::to_string(hh); return false; }
    int const rows = keep > 0 && keep < hh ? keep : hh;
    if (sy <= 0) sy = s;
    int const W = w * s, H = rows * sy;
    Bytes px;
    std::size_t start = 0;
    if (dxt) {
        int const bb = fourcc == 0x44585431 ? 8 : 16, bw = w / 4, obw = W / 4, obh = H / 4;
        int const colour = fourcc == 0x44585431 ? 32 : 96;      // the colour block's index bits
        start = h + 44 + 8;
        if (start + std::size_t(bw) * std::size_t(rows / 4) * std::size_t(bb) > c.size()) { why = "DXT pixels past the chunk"; return false; }
        px.assign(std::size_t(obw) * std::size_t(obh) * std::size_t(bb), 0);
        for (int by = 0; by < obh; ++by)
            for (int bx = 0; bx < obw; ++bx) {
                unsigned char const* src = &c[start + (std::size_t(by * 4 / sy / 4) * std::size_t(bw) + std::size_t(bx * 4 / s / 4)) * std::size_t(bb)];
                unsigned char* dst = &px[(std::size_t(by) * std::size_t(obw) + std::size_t(bx)) * std::size_t(bb)];
                std::memcpy(dst, src, std::size_t(bb));
                for (int i = 0; i < 16; ++i) {
                    int const x = (bx * 4 + (i & 3)) / s, y = (by * 4 + (i >> 2)) / sy, j = (y & 3) * 4 + (x & 3);
                    set_bits(dst, colour + 2 * i, 2, get_bits(src, colour + 2 * j, 2));
                    if (fourcc == 0x44585432 || fourcc == 0x44585433) set_bits(dst, 4 * i, 4, get_bits(src, 4 * j, 4));
                    if (fourcc == 0x44585434 || fourcc == 0x44585435) set_bits(dst, 16 + 3 * i, 3, get_bits(src, 16 + 3 * j, 3));
                }
            }
    } else if (bits == 4 || bits == 8 || bits == 16 || bits == 24 || bits == 32) {
        start = h + 44 + (bits == 4 ? 64 : bits == 8 ? 1024 : 0);
        if (start + std::size_t(w) * std::size_t(hh) * bits / 8 > c.size()) { why = "pixels past the chunk"; return false; }
        unsigned char const* sp = &c[start];
        px.assign((std::size_t(W) * std::size_t(H) * bits + 7) / 8, 0);
        // the rows are stored bottom to top: stored row r is image row height - 1 - r
        for (int r = 0; r < H; ++r) {
            int const y = H - 1 - r, sr = hh - 1 - y / sy;
            for (int x = 0; x < W; ++x) {
                std::size_t const p = std::size_t(r) * std::size_t(W) + std::size_t(x);
                std::size_t const q = std::size_t(sr) * std::size_t(w) + std::size_t(x / s);
                if (bits == 4) {
                    unsigned const v = (sp[q / 2] >> ((q & 1) ? 0 : 4)) & 0xF;
                    px[p / 2] = static_cast<unsigned char>(px[p / 2] | (v << ((p & 1) ? 0 : 4)));
                } else {
                    std::size_t const n = bits / 8;
                    std::memcpy(&px[p * n], &sp[q * n], n);
                }
            }
        }
    } else {
        why = "texture format " + std::to_string(fourcc) + " depth " + std::to_string(bits);
        return false;
    }
    if (cut && cut < px.size()) px.resize(cut);
    out.assign(c.begin(), c.begin() + std::ptrdiff_t(start));
    std::memcpy(&out[h + 4], &W, 4);
    std::memcpy(&out[h + 8], &H, 4);
    out.insert(out.end(), px.begin(), px.end());
    out.resize((out.size() + 15) / 16 * 16, 0);
    std::uint32_t const len = std::uint32_t(out.size() / 16);
    if (len > 0x7FFFF) { why = "an enlarged texture does not fit in a chunk"; return false; }
    std::uint32_t const info = (rd32(out, 4) & ~(0x7FFFFu << 7)) | (len << 7);
    std::memcpy(&out[4], &info, 4);
    return true;
}

bool tex_is(unsigned char const* t16, char const* name16) {
    for (int i = 0; i < 16; ++i)
        if (std::tolower(t16[i]) != name16[i]) return false;
    return true;
}

// a 0x31 sheet as a pack that scaled it with its art stores it: the texel rectangles of the quads drawn
// from `texs` s times larger (the layout parse_sheet reads: name, texture names, sprites of 61-byte quads)
void scale_sheet(Bytes& c, int s, std::vector<char const*> const& texs) {
    std::size_t p = 32;
    if (p >= c.size()) return;
    p += 1 + 16 * std::size_t(c[p]);
    if (p + 2 > c.size()) return;
    unsigned const n = c[p] | (c[p + 1] << 8);
    p += 2;
    for (unsigned i = 0; i < n && p < c.size(); ++i) {
        unsigned const nq = c[p++];
        for (unsigned k = 0; k < nq && p + 61 <= c.size(); ++k, p += 61) {
            bool hit = false;
            for (char const* t : texs) hit = hit || tex_is(&c[p + 45], t);
            if (!hit) continue;
            for (std::size_t f : {std::size_t(16), std::size_t(18), std::size_t(20), std::size_t(22)}) {
                std::uint16_t v;
                std::memcpy(&v, &c[p + f], 2);
                v = std::uint16_t(v * s);
                std::memcpy(&c[p + f], &v, 2);
            }
        }
    }
}

struct Opts {
    int s = 8;                  // every piece's scale
    bool sheets = true;         // scale the sheets with it
    int newtex_s = 0;           // > 0: newtex alone at this scale, the rest as the game's
    bool newtex_sheet = false;  // with newtex_s: newtex's rectangles in win00 scaled with it
    int newtex_sy = 0;          // with newtex_s: newtex's height at this scale instead
    int sheet_s = 0;            // > 0: both sheets scaled by this, whatever the textures are
    bool newtex_tall = false;   // newtex at the game's width and twice its height, the stock art on top
    bool cut = false;           // newtex last in its DAT, its pixels cut short
};

char const* const kWinTex[] = {"menu    newtex  ", "menu    hfr1    ", "menu    vfr1    ", "menu    corner  "};
char const* const kMenuTex[] = {"font    moji    ", "menu    gauge   ", "font    font    ", "menu    menu2fon"};

// a window type's DAT (menu false) or the menu DAT with its UI art enlarged per `o`
bool hd_dat(Bytes const& dat, bool menu, Opts const& o, Bytes& out, std::string& why) {
    Bytes tail, last;
    std::vector<Bytes> const cs = chunks_of(dat, tail);
    out.clear();
    for (Bytes const& c : cs) {
        unsigned const type = rd32(c, 4) & 0x7F;
        Bytes n = c;
        if (type == 0x20) {
            for (int k = 0; k < 4; ++k) {
                char const* const nm = menu ? kMenuTex[k] : kWinTex[k];
                if (!name_at(c, 17, nm)) continue;
                bool const newtex = !menu && k == 0;
                int const s = o.newtex_s ? (newtex ? o.newtex_s : 1) : o.s;
                if (s > 1 && !enlarge_chunk(c, s, menu && k == 0 ? 64 : 0, 0, n, why, newtex ? o.newtex_sy : 0)) {
                    why = std::string(nm) + ": " + why;
                    return false;
                }
                if (newtex && o.newtex_tall) {     // the pixels twice over: the top rows are the stock art in
                    std::size_t const start = 0x21 + 44 + 8;   // DXT (top first) and uncompressed (bottom first) alike
                    if (rd32(c, 0x21 + 40) < 0x44585431 || rd32(c, 0x21 + 40) > 0x44585435) { why = "newtex_tall wants DXT"; return false; }
                    Bytes px(c.begin() + std::ptrdiff_t(start), c.end());
                    std::int32_t h2 = 0;
                    std::memcpy(&h2, &c[0x21 + 8], 4);
                    std::int32_t w2 = 0;
                    std::memcpy(&w2, &c[0x21 + 4], 4);
                    std::size_t const need = std::size_t(w2 / 4) * std::size_t(h2 / 4) * (rd32(c, 0x21 + 40) == 0x44585431 ? 8 : 16);
                    px.resize(need);
                    n.assign(c.begin(), c.begin() + std::ptrdiff_t(start));
                    n.insert(n.end(), px.begin(), px.end());
                    n.insert(n.end(), px.begin(), px.end());
                    h2 *= 2;
                    std::memcpy(&n[0x21 + 8], &h2, 4);
                    n.resize((n.size() + 15) / 16 * 16, 0);
                    std::uint32_t const info = (rd32(n, 4) & ~(0x7FFFFu << 7)) | (std::uint32_t(n.size() / 16) << 7);
                    std::memcpy(&n[4], &info, 4);
                }
                if (newtex && o.cut) {        // n is the whole enlarged chunk: keep about half its pixels
                    std::size_t const hd_px = n.size() - (0x21 + 52);
                    if (!enlarge_chunk(c, s, 0, hd_px / 2 + 1024, last, why)) return false;
                    n.clear();
                }
            }
        } else if (type == 0x31 && (o.sheet_s > 1 || (o.sheets && o.s > 1 && !o.newtex_s))) {
            int const ss = o.sheet_s > 1 ? o.sheet_s : o.s;
            if (!menu && name_at(c, 16, "menu    win00   ")) scale_sheet(n, ss, {kWinTex[0], kWinTex[1], kWinTex[2], kWinTex[3]});
            if (menu && name_at(c, 16, "font    fontshp ")) scale_sheet(n, ss, {"font    font    "});
        } else if (type == 0x31 && o.newtex_s && o.newtex_sheet && !menu && name_at(c, 16, "menu    win00   ")) {
            scale_sheet(n, o.newtex_s, {kWinTex[0]});
        }
        out.insert(out.end(), n.begin(), n.end());
    }
    out.insert(out.end(), tail.begin(), tail.end());
    out.insert(out.end(), last.begin(), last.end());      // the cut-short newtex ends the file
    return true;
}

bool mkdirs(std::string const& path) {                    // every folder of a path ending in a backslash
    for (std::size_t i = path.find('\\', 3); i != std::string::npos; i = path.find('\\', i + 1))
        if (!fmt_fix::wmkdir(path.substr(0, i))) return false;
    return true;
}

std::string rel(std::string const& install, std::string const& path) { return path.substr(install.size()); }

// A copy of `src` under `dst` (both end with a backslash): VTABLE, FTABLE and FFXiMain.dll as they are
// (the DLL is read for the widths, never loaded), the DATs of window types `types` and the menu DAT
// with their art enlarged per `o`, and with `icons` the item DATs test_render's icons come from.
bool write_install(std::string const& src, std::string const& dst, Opts const& o, std::vector<int> const& types, bool icons,
                   std::string& why) {
    if (!mkdirs(dst)) { why = "cannot make " + dst; return false; }
    auto copy = [&](std::string const& r) {
        if (!mkdirs(dst + r.substr(0, r.rfind('\\') + 1))) return false;
        std::wstring const to = to_wide(dst + r);
        if (!CopyFileW(to_wide(src + r).c_str(), to.c_str(), FALSE)) return false;
        SetFileAttributesW(to.c_str(), FILE_ATTRIBUTE_NORMAL);
        return true;
    };
    for (char const* f : {"VTABLE.DAT", "FTABLE.DAT", "FFXiMain.dll"})
        if (!copy(f)) { why = std::string("cannot copy ") + f; return false; }
    if (icons)
        for (char const* f : {"ROM\\118\\106.DAT", "ROM\\118\\107.DAT", "ROM\\118\\108.DAT", "ROM\\118\\109.DAT", "ROM\\286\\73.DAT"})
            if (!copy(f)) { why = std::string("cannot copy ") + f; return false; }
    std::vector<std::pair<unsigned, bool>> dats;
    for (int t : types) dats.emplace_back(unsigned(13 + t), false);
    dats.emplace_back(39542u, true);
    for (auto const& d : dats) {
        std::string const path = dat_of(src, d.first);
        Bytes const in = file_bytes(path);
        if (path.empty() || in.empty()) { why = "cannot read file " + std::to_string(d.first); return false; }
        Bytes out;
        if (!hd_dat(in, d.second, o, out, why)) return false;
        std::string const r = rel(src, path);
        if (!mkdirs(dst + r.substr(0, r.rfind('\\') + 1)) || !fmt_fix::wwrite(dst + r, out)) { why = "cannot write " + r; return false; }
    }
    return true;
}

// removes a folder this test made (only under its own temp folder)
void rm_tree(std::string const& dir) {
    if (dir.find("nui_build_check_") == std::string::npos) return;
    WIN32_FIND_DATAW fd;
    HANDLE const f = FindFirstFileW(to_wide(dir + "*").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            std::wstring const n = fd.cFileName;
            if (n == L"." || n == L"..") continue;
            std::string const p = dir + std::string(n.begin(), n.end());   // the names here are ASCII
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rm_tree(p + "\\");
            else DeleteFileW(to_wide(p).c_str());
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryW(to_wide(dir).c_str());
}

bool same_quad(SpriteQuad const& a, SpriteQuad const& b) {
    return std::memcmp(a.v, b.v, sizeof a.v) == 0 && a.u == b.u && a.vv == b.vv && a.w == b.w && a.h == b.h &&
           std::memcmp(a.col, b.col, sizeof a.col) == 0 && std::memcmp(a.mode, b.mode, sizeof a.mode) == 0 &&
           std::memcmp(a.tex, b.tex, sizeof a.tex) == 0;
}

// the HD load against the stock one: false (and a FAIL [hd]) unless they are the same
bool same(std::string const& tag, Assets const& want, Assets const& got) {
    std::string bad;
    if (want.have_window != got.have_window || want.have_moji != got.have_moji || want.have_gauge != got.have_gauge ||
        want.have_title != got.have_title || want.have_wtitle != got.have_wtitle)
        bad = "pieces differ";
    else if (want.log != got.log) bad = "log differs";
    else if (std::memcmp(want.widths, got.widths, sizeof want.widths) != 0) bad = "widths differ";
    else if (want.base != got.base) bad = "the text font's baseline is " + std::to_string(got.base) + ", not " + std::to_string(want.base);
    else if (std::memcmp(want.title, got.title, sizeof want.title) != 0) bad = "title glyphs differ";
    else if (std::memcmp(want.wtitle, got.wtitle, sizeof want.wtitle) != 0) bad = "window title glyphs differ";
    else {
        bool frame = want.frame.size() == got.frame.size();
        for (std::size_t s = 0; frame && s < want.frame.size(); ++s) {
            frame = want.frame[s].size() == got.frame[s].size();
            for (std::size_t k = 0; frame && k < want.frame[s].size(); ++k) frame = same_quad(want.frame[s][k], got.frame[s][k]);
        }
        if (!frame) bad = "frame recipe differs";
        else if (want.atlas.size() != got.atlas.size()) bad = "atlas size " + std::to_string(got.atlas.size());
        else {
            std::size_t diff = 0, first = 0;
            for (std::size_t i = 0; i < want.atlas.size(); ++i)
                if (want.atlas[i] != got.atlas[i] && diff++ == 0) first = i;
            if (diff)
                bad = std::to_string(diff) + " atlas texels differ, the first at " + std::to_string(first % kAtlasW) + "," +
                      std::to_string(first / kAtlasW);
        }
    }
    if (bad.empty()) return true;
    fail("hd", tag + ": " + bad + " (" + got.log + ")");
    return false;
}

double load_ms(std::string const& inst) {
    std::vector<double> t;
    for (int i = 0; i < 7; ++i) {
        Assets a;
        double const t0 = qpc_us();
        a.load(inst, 6, 39542, true);
        t.push_back((qpc_us() - t0) / 1000);
    }
    std::sort(t.begin(), t.end());
    return t[t.size() / 2];
}

}  // namespace hd_fix

void hd_checks(std::string const& install, std::string const& dir) {
    using namespace hd_fix;
    std::string why;
    Assets stock[9], stock_m;
    for (int t = 1; t <= 8; ++t) stock[t].load(install, t, 39542, true);
    stock_m.load(install, 6, 39542, false);
    if (!stock[6].have_window || !stock[6].title_ok() || !stock[6].have_wtitle || !stock[6].have_gauge) {
        fail("hd", "the stock install does not load every piece: " + stock[6].log);
        return;
    }
    // The rule's precondition (assets.cpp, unscale_sheet): on each deciding axis the stock recipe's
    // largest extent E is in (size / 2, size], so a sheet scaled by 2 or more ends past the size and
    // one left alone does not. Read straight from the DATs, for every type and the menu DAT.
    struct Axis { char const* sheet; char const* tex; int w, h; bool du, dv; };
    static Axis const kAxes[] = {
        {"menu    win00   ", "menu    newtex  ", 128, 128, true, true}, {"menu    win00   ", "menu    hfr1    ", 32, 32, false, true},
        {"menu    win00   ", "menu    vfr1    ", 32, 32, true, false}, {"menu    win00   ", "menu    corner  ", 32, 32, true, true},
        {"font    fontshp ", "font    font    ", 256, 256, true, true}};
    for (int t = 1; t <= 9; ++t) {
        Bytes tail;
        std::vector<Bytes> const cs = chunks_of(file_bytes(dat_of(install, t <= 8 ? unsigned(13 + t) : 39542u)), tail);
        for (Axis const& ax : kAxes) {
            if ((t <= 8) != (std::strcmp(ax.sheet, "menu    win00   ") == 0)) continue;
            int eu = 0, ev = 0;
            for (Bytes const& c : cs) {
                if ((rd32(c, 4) & 0x7F) != 0x31 || !name_at(c, 16, ax.sheet)) continue;
                std::size_t p = 32;
                p += 1 + 16 * std::size_t(c[p]);
                unsigned const n = c[p] | (c[p + 1] << 8);
                p += 2;
                for (unsigned i = 0; i < n && p < c.size(); ++i) {
                    unsigned const nq = c[p++];
                    for (unsigned k = 0; k < nq && p + 61 <= c.size(); ++k, p += 61) {
                        if (!tex_is(&c[p + 45], ax.tex)) continue;
                        std::uint16_t w, h, u, v;
                        std::memcpy(&w, &c[p + 16], 2);
                        std::memcpy(&h, &c[p + 18], 2);
                        std::memcpy(&u, &c[p + 20], 2);
                        std::memcpy(&v, &c[p + 22], 2);
                        eu = std::max(eu, u + w);
                        ev = std::max(ev, v + h);
                    }
                }
            }
            bool const ok = (!ax.du || (eu * 2 > ax.w && eu <= ax.w)) && (!ax.dv || (ev * 2 > ax.h && ev <= ax.h));
            if (!ok)
                fail("hd", std::string(ax.sheet) + " " + ax.tex + (t <= 8 ? " in window type " + std::to_string(t) : std::string()) +
                               ": stock extent " + std::to_string(eu) + " x " + std::to_string(ev) + " of " + std::to_string(ax.w) +
                               " x " + std::to_string(ax.h) + " is outside (size / 2, size] on a deciding axis");
        }
    }
    int loads = 0;
    std::string hd8;
    for (int s : {2, 4, 8})
        for (bool sheets : {true, false}) {
            std::string const tag = std::to_string(s) + "x, sheets " + (sheets ? "scaled" : "left alone");
            std::string const inst = dir + "hd" + std::to_string(s) + (sheets ? "s" : "a") + "\\";
            bool const keep = s == 8 && sheets;          // timed below
            std::vector<int> const types = {1, 2, 3, 4, 5, 6, 7, 8};
            Opts o;
            o.s = s;
            o.sheets = sheets;
            if (!write_install(install, inst, o, types, false, why)) { fail("hd", tag + ": " + why); continue; }
            for (int t : types) {
                Assets a, m;
                a.load(inst, t, 39542, true);
                same(tag + ", window type " + std::to_string(t), stock[t], a);
                ++loads;
                {   // a plain rectangle is still known as one (the backend fits it), on texels that are white
                    DrawList dl;
                    Ui ui {a, dl};
                    ui.rect(10, 10, 20, 11, 0xFFFFFFFFu);
                    bool ok = dl.v.size() == 6 && solid_quad(dl.batches[0], dl.v.data());
                    for (int y = 0; ok && y < 8; ++y)
                        for (int x = 0; x < 8; ++x) ok = ok && a.atlas[std::size_t(kWhiteY + y) * kAtlasW + kWhiteX + x] == 0xFFFFFFFFu;
                    if (!ok) fail("hd", tag + ": a plain rectangle is not plain colour in window type " + std::to_string(t));
                }
                if (t == 6) {
                    m.load(inst, t, 39542, false);
                    same(tag + ", measured only", stock_m, m);
                    ++loads;
                }
            }
            if (keep) hd8 = inst;
            else rm_tree(inst);
        }
    // 3 times is not a scale a pack makes: refused by its size, the rest still loads
    {
        std::string const inst = dir + "hd3\\";
        Opts o;
        o.newtex_s = 3;
        if (!write_install(install, inst, o, {6}, false, why)) fail("hd", "3x: " + why);
        else {
            Assets a;
            a.load(inst, 6, 39542, true);
            if (a.have_window || a.log.find("newtex 384x384 not 128x128") == std::string::npos || !a.have_moji || !a.title_ok())
                fail("hd", "3x newtex not refused by its size, or the rest did not load: " + a.log);
        }
        rm_tree(inst);
    }
    // newtex at the game's width and twice its height, the stock art on top: read as before 1.3.1, its top
    // 128 rows, so every type loads as the stock one (NUI_FAULT_HD_EXACT_1X refuses it)
    {
        std::string const inst = dir + "hdtall1\\";
        std::vector<int> const types = {1, 2, 3, 4, 5, 6, 7, 8};
        Opts o;
        o.s = 1;
        o.newtex_tall = true;
        if (!write_install(install, inst, o, types, false, why)) fail("hd", "1x taller: " + why);
        else
            for (int t : types) {
                Assets a;
                a.load(inst, t, 39542, true);
                same("newtex at the game's width, twice as tall, window type " + std::to_string(t), stock[t], a);
                ++loads;
            }
        rm_tree(inst);
    }
    // newtex twice the game's width and four times its height: refused by its size, not read in part
    {
        std::string const inst = dir + "hdtall\\";
        Opts o;
        o.newtex_s = 2;
        o.newtex_sy = 4;
        if (!write_install(install, inst, o, {6}, false, why)) fail("hd", "taller than wide: " + why);
        else {
            Assets a;
            a.load(inst, 6, 39542, true);
            if (a.have_window || a.log.find("newtex 256x512 not 128x128") == std::string::npos || !a.have_moji || !a.title_ok())
                fail("hd", "a newtex scaled more in height than in width was not refused by its size: " + a.log);
        }
        rm_tree(inst);
    }
    // Shapes the rule cannot classify, named in the log (assets.cpp, unscale_sheet): the whole sheet scaled
    // 4x while only newtex was enlarged; every texture at 4x and the sheets at 2x.
    {
        struct Odd { char const* name; char const* dir; int s, newtex_s, sheet_s; char const* note; };
        static Odd const kOdd[] = {
            {"whole sheet scaled, only newtex enlarged", "hdodd1", 1, 4, 4, "win00 rectangles: hfr1 scaled, its texture is not;"},
            {"textures at 4x, sheets at 2x", "hdodd2", 4, 0, 2, "corner not at its texture's scale;"}};
        for (Odd const& d : kOdd) {
            std::string const inst = dir + d.dir + "\\";
            Opts o;
            o.s = d.s;
            o.newtex_s = d.newtex_s;
            o.sheet_s = d.sheet_s;
            if (!write_install(install, inst, o, {6}, false, why)) { fail("hd", std::string(d.name) + ": " + why); continue; }
            Assets a;
            a.load(inst, 6, 39542, true);
            if (!a.have_window || a.log.find(d.note) == std::string::npos)
                fail("hd", std::string(d.name) + ": loaded " + std::to_string(int(a.have_window)) + ", no note '" + d.note + "': " + a.log);
            rm_tree(inst);
        }
    }
    // A real pack's shape: newtex alone at 4x, hfr1, vfr1 and corner at the game's size. With the sheet left
    // alone (that pack) and with newtex's rectangles scaled with it, every type must load as the stock one.
    for (bool sheet : {false, true}) {
        std::string const tag = std::string("newtex alone at 4x, its rectangles ") + (sheet ? "scaled" : "left alone");
        std::string const inst = dir + (sheet ? "hdn4s" : "hdn4a") + "\\";
        std::vector<int> const types = {1, 2, 3, 4, 5, 6, 7, 8};
        Opts o;
        o.newtex_s = 4;
        o.newtex_sheet = sheet;
        if (!write_install(install, inst, o, types, false, why)) { fail("hd", tag + ": " + why); continue; }
        for (int t : types) {
            Assets a;
            a.load(inst, t, 39542, true);
            same(tag + ", window type " + std::to_string(t), stock[t], a);
            ++loads;
        }
        rm_tree(inst);
    }
    // an HD newtex whose pixels stop short: enough for the game's 128 rows, not for the 256 a 2x one is read
    // for. Refused, not read past the end of the DAT.
    {
        std::string const inst = dir + "hdcut\\";
        Opts o;
        o.newtex_s = 2;
        o.cut = true;
        if (!write_install(install, inst, o, {6}, false, why)) fail("hd", "cut short: " + why);
        else {
            Assets a;
            a.load(inst, 6, 39542, true);
            if (a.have_window || a.log.find("pixels past the end of the DAT") == std::string::npos)
                fail("hd", "a 2x newtex cut short was not refused by its bytes: " + a.log);
        }
        rm_tree(inst);
    }
    if (!hd8.empty()) {
        double const ms1 = load_ms(install), ms8 = load_ms(hd8);
        std::printf("  hd: %d loads compared; Assets::load (window type 6 + menu DAT, decoded), median of 7: stock %.1f ms, 8x %.1f ms\n",
                    loads, ms1, ms8);
        rm_tree(hd8);
    }
}

// ---- what a load reads, holds and reuses ---------------------------------------------------------------
// The textures above are enlarged without loss, so every block boxed down is of one colour. These are noise, in
// every format at the game's size and at 2, 4 and 8 times it: each texel of the atlas against a decode and an
// average written the plain way here, a texel at a time from the whole image.
namespace load_fix {
using hd_fix::Bytes;

// texel (x, y) of a w x h image as the client stores it: `px` its pixels, `pal` its palette
uint32_t plain_texel(unsigned char const* px, unsigned char const* pal, int w, int h, unsigned bits, std::uint32_t fourcc, int x, int y) {
    auto a8 = [](unsigned a) { return a >= 0x80 ? 255u : a * 2; };
    if (fourcc) {
        bool const one = fourcc == 0x44585431;
        unsigned char const* b = px + (std::size_t(y / 4) * std::size_t(w / 4) + std::size_t(x / 4)) * (one ? 8 : 16);
        int const j = (y & 3) * 4 + (x & 3);
        unsigned a = 255;
        if (fourcc == 0x44585432 || fourcc == 0x44585433) {
            a = hd_fix::get_bits(b, 4 * j, 4);
            a = a >= 8 ? 255 : a * 32;
        } else if (!one) {
            unsigned const i = hd_fix::get_bits(b, 16 + 3 * j, 3), a0 = b[0], a1 = b[1];
            if (i < 2) a = b[i];
            else if (a0 > a1) a = ((8 - i) * a0 + (i - 1) * a1 + 3) / 7;
            else a = i == 6 ? 0 : i == 7 ? 255 : ((6 - i) * a0 + (i - 1) * a1 + 2) / 5;
        }
        if (!one) b += 8;
        unsigned const c[2] = {unsigned(b[0] | (b[1] << 8)), unsigned(b[2] | (b[3] << 8))};
        unsigned const i = hd_fix::get_bits(b, 32 + 2 * j, 2);
        bool const four = !one || c[0] > c[1];
        if (i == 3 && !four) return 0;
        unsigned ch[2][3];
        for (int k = 0; k < 2; ++k) {
            ch[k][0] = (c[k] >> 11) * 255 / 31;
            ch[k][1] = ((c[k] >> 5) & 63) * 255 / 63;
            ch[k][2] = (c[k] & 31) * 255 / 31;
        }
        uint32_t v = a;
        for (int k = 0; k < 3; ++k)
            v = (v << 8) | (i < 2 ? ch[i][k] : !four ? (ch[0][k] + ch[1][k]) / 2 : (2 * ch[i - 2][k] + ch[3 - i][k] + 1) / 3);
        return v;
    }
    std::size_t const q = std::size_t(h - 1 - y) * std::size_t(w) + std::size_t(x);
    if (bits == 16) {
        unsigned const v = px[q * 2] | (px[q * 2 + 1] << 8);
        return ((v & 0x8000) ? 0xFF000000u : 0u) | (((v >> 10) & 31) * 255 / 31) << 16 | (((v >> 5) & 31) * 255 / 31) << 8 | (v & 31) * 255 / 31;
    }
    unsigned char const* e = bits == 4 ? pal + 4 * ((px[q / 2] >> ((q & 1) ? 0 : 4)) & 15) : bits == 8 ? pal + 4 * px[q] : px + q * (bits / 8);
    return (bits == 24 ? 255u : a8(e[3])) << 24 | uint32_t(e[2]) << 16 | uint32_t(e[1]) << 8 | e[0];
}

struct Piece { char const* name16; int w, h, ax, ay; };
Piece const kWin[] = {{"menu    newtex  ", 128, 128, kBodyX, kBodyY}, {"menu    hfr1    ", 32, 32, kHfrX, kHfrY},
                      {"menu    vfr1    ", 32, 32, kVfrX, kVfrY}, {"menu    corner  ", 32, 32, kCornerX, kCornerY}};
Piece const kMenu[] = {{"font    moji    ", 1024, 32, kMojiX, kMojiY}, {"menu    gauge   ", 64, 64, kGaugeX, kGaugeY},
                       {"font    font    ", 256, 256, kFontX, kFontY}, {"menu    menu2fon", 256, 256, kM2fX, kM2fY}};

// one texture chunk of noise with runs of equal, clear and opaque texels in it, as art has them
Bytes noise(Rng& r, Piece const& p, int s, unsigned bits, std::uint32_t fourcc) {
    Bytes c = fmt_fix::tex_chunk(p.name16, p.w * s, p.h * s, bits, fourcc);
    std::size_t const start = 77 + (fourcc ? 8 : 0), pal = bits == 4 ? 64 : bits == 8 ? 1024 : 0;
    std::size_t const unit = fourcc == 0x44585431 ? 8 : 16;
    for (std::size_t i = start; i < start + pal; ++i) c[i] = static_cast<unsigned char>(r.next());
    for (std::size_t i = start + pal; i < c.size(); i += unit) {
        int const kind = r.in(0, 9);
        for (std::size_t k = i; k < std::min(i + unit, c.size()); ++k)
            c[k] = static_cast<unsigned char>(kind == 0 && k >= start + pal + unit ? c[k - unit] : kind == 1 ? 0 : kind == 2 ? 0xFF : r.next());
        if (unit == 16 && fourcc && kind > 6) std::memset(&c[i], kind == 7 ? 0 : 0xFF, std::min<std::size_t>(8, c.size() - i));
    }
    return c;
}

// the atlas against the plain decode of chunk c; the texels that differ
int wrong(Assets const& a, Piece const& p, Bytes const& c, int s, unsigned bits, std::uint32_t fourcc) {
    unsigned char const* const pal = &c[77];
    unsigned char const* const px = pal + (fourcc ? 8 : bits == 4 ? 64 : bits == 8 ? 1024 : 0);
    int bad = 0;
    for (int y = 0; y < p.h; ++y)
        for (int x = 0; x < p.w; ++x) {
            std::uint64_t n = std::uint64_t(s) * std::uint64_t(s), sa = 0, w[3] = {}, u[3] = {};
            uint32_t want = 0;
            for (int j = 0; j < s * s; ++j) {
                want = plain_texel(px, pal, p.w * s, p.h * s, bits, fourcc, x * s + j % s, y * s + j / s);
                sa += want >> 24;
                for (int k = 0; k < 3; ++k) {
                    w[k] += std::uint64_t((want >> (8 * k)) & 255) * (want >> 24);
                    u[k] += (want >> (8 * k)) & 255;
                }
            }
            if (s > 1) {
                want = uint32_t((sa + n / 2) / n) << 24;
                for (int k = 0; k < 3; ++k) want |= uint32_t(sa ? (w[k] + sa / 2) / sa : (u[k] + n / 2) / n) << (8 * k);
            }
            if (a.atlas[std::size_t(p.ay + y) * kAtlasW + std::size_t(p.ax + x)] != want) ++bad;
        }
    return bad;
}

bool equal(Assets const& a, Assets const& b) {
    bool ok = a.log == b.log && a.atlas == b.atlas && a.have_window == b.have_window && a.have_moji == b.have_moji && a.have_gauge == b.have_gauge &&
              a.have_title == b.have_title && a.have_wtitle == b.have_wtitle && std::memcmp(a.widths, b.widths, sizeof a.widths) == 0 &&
              std::memcmp(a.title, b.title, sizeof a.title) == 0 && std::memcmp(a.wtitle, b.wtitle, sizeof a.wtitle) == 0 &&
              a.widths_from_game == b.widths_from_game && a.base == b.base && a.frame.size() == b.frame.size();
    for (std::size_t s = 0; ok && s < a.frame.size(); ++s) {
        ok = a.frame[s].size() == b.frame[s].size();
        for (std::size_t k = 0; ok && k < a.frame[s].size(); ++k) ok = hd_fix::same_quad(a.frame[s][k], b.frame[s][k]);
    }
    return ok;
}
}  // namespace load_fix

void load_checks(std::string const& install, std::string const& dir) {
    using namespace load_fix;
    // 1. noise in every format and scale, a menu DAT and a window type of it
    Bytes const win00 = fmt_fix::win00_chunk(install);
    Rng r(1202);
    struct Case { char const* name; unsigned bits; std::uint32_t fourcc; };
    static Case const kCases[] = {{"DXT1", 0, 0x44585431}, {"DXT3", 0, 0x44585433}, {"DXT5", 0, 0x44585435}, {"4 bit", 4, 0},
                                  {"8 bit", 8, 0}, {"16 bit", 16, 0}, {"24 bit", 24, 0}, {"32 bit", 32, 0}};
    std::string const inst = dir + "noise\\";
    std::size_t temp = 0;
    int pieces = 0;
    for (Case const& c : kCases)
        for (int s : {1, 2, 4, 8}) {
            std::string const tag = std::string(c.name) + " noise at " + std::to_string(s) + "x";
            if (!fmt_fix::make_install(inst, win00, 32, 0, true)) { fail("hd", tag + ": cannot write the fixture install"); return; }
            Bytes win, menu, cs[8];
            int at[8] = {};
            for (int i = 0; i < 8; ++i) {
                Piece const& p = i < 4 ? kWin[i] : kMenu[i - 4];
                // what fits in a chunk (8 MB) and in the time a test has: the fonts only DXT at 8x, the moji to 2x
                at[i] = (i == 4 && s > 2) || (i > 5 && s == 8 && !c.fourcc) ? 1 : s;
                cs[i] = noise(r, p, at[i], c.bits, c.fourcc);
                Bytes& to = i < 4 ? win : menu;
                to.insert(to.end(), cs[i].begin(), cs[i].end());
            }
            win.insert(win.end(), win00.begin(), win00.end());
            if (!fmt_fix::wwrite(inst + "ROM\\0\\19.DAT", win) || !fmt_fix::wwrite(inst + "ROM\\119\\51.DAT", menu)) {
                fail("hd", tag + ": cannot write the DATs");
                return;
            }
            Assets a;
            a.load(inst, 6, 39542, true);
            temp = std::max(temp, a.temp_bytes);
            if (!a.have_window || !a.have_moji || !a.have_gauge || !a.have_wtitle) { fail("hd", tag + ": " + a.log); continue; }
            for (int i = 0; i < 8; ++i, ++pieces) {
                Piece const& p = i < 4 ? kWin[i] : kMenu[i - 4];
                if (int const bad = wrong(a, p, cs[i], at[i], c.bits, c.fourcc))
                    fail("hd", tag + ": " + std::to_string(bad) + " texels of " + p.name16 + " differ from the plain decode and average");
            }
        }
    if (temp > 400 * 1024) fail("hd", "a load held " + std::to_string(temp / 1024) + " KB for one texture (400: a strip of it, at any scale)");
    // 2. the menu DAT's part from an earlier load: the same as a load of its own, in every window type
    Assets have;
    have.load(install, 6, 39542, true);
    std::size_t meas = 0, pix = 0, own = 0;
    for (int t = 1; t <= 8; ++t)
        for (bool pixels : {false, true}) {
            Assets a, b;
            a.load(install, t, 39542, pixels);
            b.load(install, t, 39542, pixels, &have);
            if (!equal(a, b)) fail("assets", "window type " + std::to_string(t) + (pixels ? ", pixels" : "") + ": the reused menu part differs: " + b.log);
            own = std::max(own, a.read_bytes);
            (pixels ? pix : meas) = std::max(pixels ? pix : meas, b.read_bytes);
        }
    std::printf("  load: %d noise pieces equal the plain decode, %u KB held at most; menu DAT and window DAT read: own load %u KB, reusing %u KB, "
                "without pixels %u KB\n", pieces, unsigned(temp / 1024), unsigned(own / 1024), unsigned(pix / 1024), unsigned(meas / 1024));
    if (own > 1024 * 1024) fail("assets", "a load read " + std::to_string(own / 1024) + " KB of its DATs (1024: the pieces and the chunk headers)");
    if (meas > 64 * 1024) fail("assets", "a load that reuses the menu part, without pixels, read " + std::to_string(meas / 1024) + " KB (64: the window DAT)");
    if (pix > 256 * 1024) fail("assets", "a load that reuses the menu part read " + std::to_string(pix / 1024) + " KB (256: its four textures, the window DAT)");
    // 3. never from another install, nor from where a piece no longer is
    hd_fix::Opts o;
    o.s = 1;
    std::string why;
    std::string const moved = dir + "moved\\";
    if (!hd_fix::write_install(install, moved, o, {6}, false, why)) { fail("assets", "moved: " + why); return; }
    std::string const menu_path = moved + "ROM\\119\\51.DAT";
    Bytes dat = file_bytes(dat_of(moved, 39542)), tail;
    std::vector<Bytes> cs = hd_fix::chunks_of(dat, tail);
    if (dat_of(moved, 39542) != menu_path || cs.size() < 40) { fail("assets", "moved: the menu DAT is not where this test expects it"); return; }
    Assets before;
    before.load(moved, 6, 39542, true);
    dat.clear();                          // the two fonts' chunks (of one size) change places; another gauge and glyph table
    std::size_t f1 = 0, f2 = 0;
    for (std::size_t i = 0; i < cs.size(); ++i) {
        if (hd_fix::name_at(cs[i], 17, "font    font    ")) f1 = i;
        if (hd_fix::name_at(cs[i], 17, "menu    menu2fon")) f2 = i;
    }
    if (!f1 || !f2 || cs[f1].size() != cs[f2].size()) { fail("assets", "moved: the two fonts' chunks are not of one size"); return; }
    std::swap(cs[f1], cs[f2]);
    for (std::size_t i = 0; i < cs.size(); ++i) {
        if (hd_fix::name_at(cs[i], 17, "menu    gauge   ")) for (std::size_t k = 0x21 + 52; k < cs[i].size(); ++k) cs[i][k] ^= 0x55;
        if (hd_fix::name_at(cs[i], 16, "font    fontshp ")) cs[i][32 + 1 + 16 * cs[i][32] + 2 + 1 + 16] ^= 1;
        dat.insert(dat.end(), cs[i].begin(), cs[i].end());
    }
    if (!fmt_fix::wwrite(menu_path, dat)) { fail("assets", "moved: cannot write the menu DAT"); return; }
    Assets fresh, from_other, from_before;
    fresh.load(moved, 6, 39542, true);
    from_other.load(moved, 6, 39542, true, &have);
    from_before.load(moved, 6, 39542, true, &before);
    if (equal(fresh, have)) fail("assets", "the changed menu DAT loads as the install's own: this check proves nothing");
    if (!equal(fresh, from_other)) fail("assets", "the menu part of another install was reused");
    if (!equal(fresh, from_before)) fail("assets", "a menu DAT whose pieces moved was read where they were");
    // the text font's baseline is the font's: its first row of cells four pixels higher; cells without ink; cells all ink
    std::size_t moji = cs.size();
    for (std::size_t i = 0; i < cs.size(); ++i) if (hd_fix::name_at(cs[i], 17, "font    moji    ")) moji = i;
    std::uint32_t fourcc = 0;
    if (moji < cs.size()) std::memcpy(&fourcc, &cs[moji][0x21 + 40], 4);
    std::size_t const strip = 1024 / 4 * (fourcc == 0x44585431 ? 8 : 16), px = 77 + 8;       // four rows, the first of them
    if (fourcc < 0x44585431 || fourcc > 0x44585435 || cs[moji].size() < px + 4 * strip) { fail("assets", "moved: the text font is not where this test expects it"); return; }
    Bytes const own_moji = cs[moji];
    struct { char const* what; int want; } const fonts[] = {{"four pixels higher", 10}, {"without ink", kMojiBase}, {"all ink", kMojiBase}};
    for (int k = 0; k < 3; ++k) {
        cs[moji] = own_moji;
        auto const at = cs[moji].begin() + std::ptrdiff_t(px), end = at + std::ptrdiff_t(4 * strip);
        if (k == 0) { std::copy(at + std::ptrdiff_t(strip), end, at); std::fill(end - std::ptrdiff_t(strip), end, static_cast<unsigned char>(0)); }
        else std::fill(at, end, static_cast<unsigned char>(k == 1 ? 0 : 0xFF));
        dat.clear();
        for (Bytes const& c : cs) dat.insert(dat.end(), c.begin(), c.end());
        if (!fmt_fix::wwrite(menu_path, dat)) { fail("assets", "moved: cannot write the menu DAT"); return; }
        Assets with, without, again;
        with.load(moved, 6, 39542, true);
        without.load(moved, 6, 39542, false);
        again.load(moved, 6, 39542, false, &with);
        if (!with.have_moji || with.base != fonts[k].want || without.base != fonts[k].want || again.base != fonts[k].want)
            fail("assets", std::string("the baseline of a text font ") + fonts[k].what + ": " + std::to_string(with.base) + ", without pixels " +
                 std::to_string(without.base) + ", reused " + std::to_string(again.base) + ", want " + std::to_string(fonts[k].want));
    }
    hd_fix::rm_tree(moved);
    // 4. the widths wherever they are in FFXiMain.dll: across the end of a window the search reads
    for (std::size_t at : {std::size_t(0), std::size_t(65536 - 111), std::size_t(65536 - 60), std::size_t(65536 - 8), std::size_t(65536), std::size_t(140000)}) {
        std::string const d = dir + "dll" + std::to_string(at) + "\\";
        static unsigned char const pat[] = {0x0B, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x07, 0x07, 0x0A, 0x08, 0x0D, 0x0B, 0x05};
        Bytes dll(at + 16 + 96, 0x0B);
        std::memcpy(&dll[at], pat, sizeof pat);
        for (int i = 8; i < 96; ++i) dll[at + 8 + std::size_t(i)] = static_cast<unsigned char>(i + 1);
        Assets a;
        if (!fmt_fix::wmkdir(d) || !fmt_fix::wwrite(d + "FFXiMain.dll", dll)) { fail("assets", "cannot write a stand-in FFXiMain.dll"); return; }
        a.load(d, 6, 39542, false);
        if (!a.widths_from_game || a.widths[7] != 5 || a.widths[8] != 9 || a.widths[95] != 96)
            fail("assets", "the widths at byte " + std::to_string(at) + " of FFXiMain.dll were not found");
        hd_fix::rm_tree(d);
    }
    hd_fix::rm_tree(inst);
}

// test_build hdinstall <install> <out dir> [scale]: the HD copy build_render_test.sh can be pointed at
int hd_install_main(std::string install, std::string out, int s) {
    if (install.back() != '\\') install += '\\';
    if (out.back() != '\\') out += '\\';
    if (s != 2 && s != 4 && s != 8) { std::printf("hdinstall: scale 2, 4 or 8\n"); return 2; }
    hd_fix::Opts o;
    o.s = s;
    std::string why;
    if (!hd_fix::write_install(install, out, o, {1, 2, 3, 4, 5, 6, 7, 8}, true, why)) {
        std::printf("hdinstall: %s\n", why.c_str());
        return 1;
    }
    std::printf("hdinstall: %dx copy of %s in %s\n", s, install.c_str(), out.c_str());
    return 0;
}

void review_checks(std::string const& install, std::string const& fixtures) {
    std::string const dir = temp_dir();
    int const f0 = g_fail;
    assets_checks(install);               // first: the loads below read other install folders
    decode_checks(dir);
    sig_checks(dir);
    jpeg_checks(fixtures);
    pic_checks();
    read_checks(dir);
    clamp_checks();
    title_checks();
    recipe_checks(install, dir);
    format_checks(install, dir);
    hd_checks(install, dir);
    load_checks(install, dir);
    handles_checks();
    pages_checks();
    std::printf("  review checks (decode sig jpeg pic read clamp title recipe assets fmt hd handles pages): %d failed\n", g_fail - f0);
}

#endif

}  // namespace

#ifdef NUI_HAVE_REVIEW_CHECKS
#include "font_checks.hpp"
#endif

namespace {

// ---- bench ---------------------------------------------------------------------------------------------
double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}
void bench(std::vector<FixState> const& fx) {
#ifdef NUI_TEST_REFERENCE
    char const* const which = "reference (before 1.2.0)";
#else
    char const* const which = "1.2.0";
#endif
    std::printf("bench, %s: us per call, median of 300 (parse = text -> cmds incl. the host's copy before 1.2.0; build = a fresh\n"
                "list as the host makes one: ops_replay, which merges in 1.2.0; draw = ops_draw only; merge = merge_batches only)\n", which);
    std::printf("  %-14s %6s %5s %8s %8s %8s %8s %8s %6s %6s\n", "layer", "bytes", "quads", "parse", "build", "draw", "merge", "total",
                "batch0", "batch1");
    char const* names[17] = {};
    names[1] = "info"; names[2] = "bar"; names[3] = "ws"; names[4] = "recasts"; names[5] = "party"; names[6] = "target";
    names[7] = "gear"; names[16] = "target.over"; names[14] = "party.under"; names[15] = "party.over";
    double tot[4] = {0, 0, 0, 0};
    std::size_t tb0 = 0, tb1 = 0;
    for (FixState const& st : fx) {
        double sum[4] = {0, 0, 0, 0};
        std::size_t b0 = 0, b1 = 0;
        for (FixLayer const& L : st.layers) {
            std::vector<double> tp, tbuild, tdraw, tmerge;
            DrawList raw, rep;
            for (int i = 0; i < 300; ++i) {
                std::vector<Cmd> cmds;
                std::string err;
                double const t0 = qpc_us();
#ifdef NUI_TEST_REFERENCE
                ops_parse(std::string(L.text.data(), L.text.size()), cmds, err);   // the host copied the text before 1.2.0
#else
                ops_parse(L.text.data(), L.text.size(), cmds, err);
#endif
                double const t1 = qpc_us();
                {
                    DrawList dl;
                    dl.clear();
                    dl.ox = L.ox; dl.oy = L.oy;
                    Ui ui {*g_assets, dl};
                    double const a = qpc_us();
                    ops_replay(ui, cmds, &g_store, nullptr);
                    tbuild.push_back(qpc_us() - a);
                    if (i == 0) rep = dl;
                }
                {
                    DrawList dl;
                    dl.clear();
                    dl.ox = L.ox; dl.oy = L.oy;
                    Ui ui {*g_assets, dl};
                    double const a = qpc_us();
                    ops_draw(ui, cmds, &g_store, nullptr);
                    double const b = qpc_us();
                    tdraw.push_back(b - a);
                    merge_batches(dl);
                    tmerge.push_back(qpc_us() - b);
                    if (i == 0) raw = dl;
                }
                tp.push_back(t1 - t0);
            }
            // batches without the merge: the reference's ops_replay never merges; 1.2.0's draw before merge_batches
            DrawList nm;
            {
                std::vector<Cmd> cmds;
                std::string err;
                ops_parse(L.text, cmds, err);
                nm.ox = L.ox; nm.oy = L.oy;
                Ui ui {*g_assets, nm};
                ops_draw(ui, cmds, &g_store, nullptr);
            }
            double const p = median(tp), bu = median(tbuild), dr = median(tdraw), me = median(tmerge);
            std::printf("  %-8s %-5s %6u %5u %8.1f %8.1f %8.1f %8.1f %8.1f %6u %6u\n", st.name.c_str(),
                        names[L.id] ? names[L.id] : std::to_string(L.id).c_str(), unsigned(L.text.size()), unsigned(rep.v.size() / 6),
                        p, bu, dr, me, p + bu, unsigned(nm.batches.size()), unsigned(rep.batches.size()));
            sum[0] += p; sum[1] += bu; sum[2] += dr; sum[3] += me;
            b0 += nm.batches.size();
            b1 += rep.batches.size();
        }
        std::printf("  %-14s %6s %5s %8.1f %8.1f %8.1f %8.1f %8.1f %6u %6u\n", (st.name + " all").c_str(), "", "", sum[0], sum[1], sum[2],
                    sum[3], sum[0] + sum[1], unsigned(b0), unsigned(b1));
        for (int k = 0; k < 4; ++k) tot[k] += sum[k];
        tb0 += b0;
        tb1 += b1;
    }
    std::printf("  %-14s %6s %5s %8.1f %8.1f %8.1f %8.1f %8.1f %6u %6u\n", "five states", "", "", tot[0], tot[1], tot[2], tot[3],
                tot[0] + tot[1], unsigned(tb0), unsigned(tb1));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::printf("usage: test_build dump|check|bench <install dir> <fixtures dir> [ref.bin]\n"
                    "       test_build hdinstall <install dir> <out dir> [scale]\n");
        return 2;
    }
    std::string const mode = argv[1], install = argv[2], fix = argv[3];
#ifdef NUI_HAVE_REVIEW_CHECKS
    if (mode == "hdinstall") return hd_install_main(install, fix, argc > 4 ? std::atoi(argv[4]) : 8);
#endif
    static Assets a;
    if (!a.load(install, 6, 39542, false) || !a.have_window) {
        std::printf("test_build: cannot load the window art from %s: %s\n", install.c_str(), a.log.c_str());
        return 2;
    }
    g_assets = &a;
    g_store.ffxi = install;
    std::vector<FixState> const fx = load_fixtures(fix);
    if (mode == "bench") {
        bench(fx);
        return g_fail ? 1 : 0;
    }
    if (argc < 5) return 2;
    Stream s;
    s.writing = mode == "dump";
    s.f = std::fopen(argv[4], s.writing ? "wb" : "rb");
    if (!s.f) { std::printf("test_build: cannot open %s\n", argv[4]); return 2; }
    double const t0 = qpc_us();
#ifdef NUI_HAVE_REVIEW_CHECKS
    if (!s.writing) font_checks::run(fix);
    if (!s.writing) review_checks(install, fix);
#endif
    records(s, fx);
    if (!s.writing) {
        char extra = 0;
        if (std::fread(&extra, 1, 1, s.f) == 1) fail("parse", "the reference stream has more records");
    }
    std::fclose(s.f);
    std::printf("  %s: %ld records (%s) in %.0f ms\n", s.writing ? "reference written" : "compared with the reference",
                s.records, s.writing ? argv[4] : "parse, quad, draw", (qpc_us() - t0) / 1000);
    if (mode == "check") {
#ifdef NUI_TEST_REFERENCE
        std::printf("test_build: check needs the library under test, not the reference build\n");
        return 2;
#else
        merge_checks(fx);
        order_checks();
        scroll_checks(fx, fix);
        merge_thread_checks(fx);
        num_checks();
#endif
    }
    if (g_fail) {
        std::printf("test_build: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("test_build: %s ok\n", mode.c_str());
    return 0;
}
