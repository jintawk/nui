// merge_test.cpp - merge_batches natively on Linux under the address and undefined-behaviour sanitizers: lists drawn
// into, merged, replayed and merged again in every order. No game files.
//
//   sh test/hd_linux/run.sh
//
// Checked after every step: DrawList::order is empty or names each quad once, and the quad in each place is the one
// that was drawn there. test_build.cpp ([merge]) has the overlap rule; here a read past the end of a list is the point.
#include "client.hpp"
#include "ui.hpp"

#include <cstdio>
#include <vector>

// assets.cpp is linked for ui.cpp's sake; no file is read here
namespace nui {
bool file_read(std::string const&, std::vector<unsigned char>&, std::uint64_t, std::size_t, std::uint64_t*) { return false; }
bool file_read_at(std::string const&, std::uint64_t, void*, std::size_t) { return false; }
FileAt::FileAt(std::string const&) : h(nullptr) {}
FileAt::~FileAt() {}
bool FileAt::read(std::uint64_t, void*, std::size_t) const { return false; }
}  // namespace nui

namespace {

int g_fail = 0;

struct Rng {
    unsigned s;
    int in(int a, int b) { s = s * 1103515245u + 12345u; return a + int((s >> 8) % unsigned(b - a + 1)); }
};

// quad q of the list has its number as its colour; in drawn order when order is empty
bool in_order(nui::DrawList const& d) {
    std::size_t const n = d.v.size() / 6;
    if (!d.order.empty() && d.order.size() != n) return false;
    std::vector<char> seen(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        std::size_t const at = d.order.empty() ? i : d.order[i];
        if (at >= n || seen[at] || d.v[i * 6].col != std::uint32_t(at)) return false;
        seen[at] = 1;
    }
    return true;
}

void draw(nui::DrawList& d, Rng& r, int n) {
    for (int i = 0; i < n; ++i) {
        float const x = float(r.in(0, 200)), y = float(r.in(0, 200)), w = float(r.in(1, 60));
        d.quad(r.in(0, 3), r.in(0, 1), x, y, x + w, y + 10, 0, 0, w, 10, std::uint32_t(d.v.size() / 6));
    }
}

}  // namespace

int main() {
    Rng r {7};
    int merges = 0, moved = 0;
    for (int i = 0; i < 4000 && !g_fail; ++i) {
        nui::DrawList d;
        for (int step = r.in(1, 6); step > 0 && !g_fail; --step) {
            int const what = r.in(0, 9);
            if (what == 0) d.clear();                                      // the list used again for another frame
            else if (what == 1) { nui::DrawList const copy = d; d = copy; } // kept and drawn again
            draw(d, r, r.in(0, 80));
            for (int again = r.in(0, 2); again > 0; --again) {
                nui::merge_batches(d, r.in(0, 1) != 0);
                ++merges;
                moved += !d.order.empty();
            }
            // drawn into after the last merge: order is short until the next one, which completes it
            nui::DrawList m = d;
            nui::merge_batches(m);
            if (!in_order(m)) { std::printf("FAIL [merge] list %d: order is not the drawn one\n", i); g_fail = 1; }
        }
    }
    if (moved < 1000) { std::printf("FAIL [merge] only %d merges moved a quad\n", moved); g_fail = 1; }
    std::printf("merge_test: %d merges, %d with quads moved, %s\n", merges, moved, g_fail ? "FAILED" : "all pass");
    return g_fail;
}
