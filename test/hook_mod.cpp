// hook_mod.cpp - a bare UiHook module for hook_matrix.exe, built in variants (build_test.sh):
//
//   -DHOOKMOD_NAME=\"a\"        its client name
//   -DUIHOOK_REV=n              the revision it claims (default: this header's; 4 = a simulated newer one)
//   -DHOOKMOD_ORDER=n           the draw order it registers with
//   -DHOOKMOD_REV1              built from revision 1's header as it shipped (test/uihook_rev1/UiHook.h)
//   -DHOOKMOD_RULE2             revision 2: the third-party build's rule, in a dispatcher written here from
//                               the rule alone (rule2_draw), so the matrix can hold revision 3 against it
//   -DUIHOOK_TEST_SIG_BLIND     its own signature scan never finds the wrapper (an older module after a
//                               client update): it can only join a hook another module installed
//   -DHOOKMOD_NO_DETACH         its DllMain does not unregister: unloading leaves a dead client record
//   -DHOOKMOD_ABI1              built from the frozen pre-release header (test/abi1/UiHook_abi1.h)
//   -DUIHOOK_FAULT_*            a deliberately broken UiHook (the self-test requires the matrix to fail)
//
// Its draw callback lives in this DLL (so unloading it really unmaps it) and reports to the host's
// sink with the module's tag. m_extra registers more clients of this module (the full table test).
#ifdef HOOKMOD_RULE2
#define UIHOOK_REV 2
struct UiBus;
static void rule2_draw(UiBus* bus, void* renderer, void* device);
#define UIHOOK_TEST_DISPATCH(bus, renderer, device) rule2_draw(bus, renderer, device)
#endif
#ifdef HOOKMOD_REV1
#include "uihook_rev1/UiHook.h"          // its include guard keeps the current header out
#endif
#ifdef HOOKMOD_ABI1
#include "abi1/UiHook_abi1.h"
#else
#include "hook_layout.hpp"
#endif

#ifndef HOOKMOD_NAME
#define HOOKMOD_NAME "m"
#endif
#ifndef HOOKMOD_ORDER
#define HOOKMOD_ORDER 0
#endif

#ifdef HOOKMOD_RULE2
// Revision 2's rule: the clients live and enabled when the frame begins, the lowest order first, equal
// orders by slot; one that has left or was disabled before its turn is skipped. Repeated selection, not a sort.
static void rule2_draw(UiBus* bus, void* renderer, void* device) {
    bool waiting[UIHOOK_MAX_CLIENTS];
    long order[UIHOOK_MAX_CLIENTS];
    for (int i = 0; i < UIHOOK_MAX_CLIENTS; ++i) {
        waiting[i] = bus->clients[i].occupied == 2 && bus->clients[i].enabled;
        order[i] = bus->clients[i].order;
    }
    for (;;) {
        int next = -1;
        for (int i = 0; i < UIHOOK_MAX_CLIENTS; ++i)
            if (waiting[i] && (next < 0 || order[i] < order[next])) next = i;
        if (next < 0) return;
        waiting[next] = false;
        UiClient& c = bus->clients[next];
        uihook_draw_fn const draw = c.draw;
        if (c.occupied != 2 || !c.enabled || !draw) continue;
        if (!uihook_detail::client_alive(c, reinterpret_cast<void const*>(draw))) {
            uihook_detail::reclaim_dead(bus, next);
            continue;
        }
        draw(c.user, renderer, device);
    }
}
#endif

typedef void(__cdecl* sink_fn)(int tag, void* renderer, void* device);

namespace {
UiBus* g_bus = nullptr;
int g_slot = -1;
sink_fn g_sink = nullptr;
int g_tag = 0;
char g_layout[4096];

void UIHOOK_ALIGN_STACK __cdecl my_draw(void*, void* renderer, void* device) {
    if (g_sink) g_sink(g_tag, renderer, device);
}
#ifndef HOOKMOD_ABI1
void UIHOOK_ALIGN_STACK __cdecl extra_draw(void* user, void* renderer, void* device) {
    if (g_sink) g_sink(static_cast<int>(reinterpret_cast<std::uintptr_t>(user)), renderer, device);
}
#endif
}  // namespace

extern "C" {
// slot >= 0, or a UIHOOK_JOIN_* code (ABI 1: -1 not hooked, -3 full, -4 no bus)
__declspec(dllexport) int __cdecl m_start(sink_fn sink, int tag) {
    g_sink = sink;
    g_tag = tag;
    if (!g_bus) g_bus = uihook_attach();
    if (!g_bus) return -4;
    if (g_slot >= 0) return g_slot;
#ifdef HOOKMOD_ABI1
    if (!uihook_ensure_hook(g_bus)) return -1;
    g_slot = uihook_register(g_bus, &my_draw, nullptr);
    return g_slot >= 0 ? g_slot : -3;
#else
    int const r = uihook_join(g_bus, &my_draw, nullptr, HOOKMOD_NAME, HOOKMOD_ORDER);
    if (r >= 0) g_slot = r;
    return r;
#endif
}
__declspec(dllexport) void __cdecl m_stop() {
    uihook_unregister(g_bus, g_slot, true);
    g_slot = -1;
}
#ifndef HOOKMOD_ABI1
// one more client of this module, reporting to the sink as `tag`: a slot, or a UIHOOK_JOIN_* code
__declspec(dllexport) int __cdecl m_extra(int tag, long order) {
    return uihook_join(g_bus, &extra_draw, reinterpret_cast<void*>(static_cast<std::uintptr_t>(tag)), "extra", order);
}
__declspec(dllexport) void __cdecl m_drop(int slot) { uihook_unregister(g_bus, slot, false); }
#ifndef HOOKMOD_REV1
__declspec(dllexport) void __cdecl m_set_order(int slot, long order) { uihook_set_order(g_bus, slot, order); }
#endif
#endif
// review HOOK-1: this module's site write (UiHook.h write_site), aimed at a test buffer
__declspec(dllexport) int __cdecl m_write8(void* site, unsigned char const* want, unsigned char const* expect) {
#ifdef HOOKMOD_ABI1
    (void)site; (void)want; (void)expect;
    return -1;
#else
    return uihook_detail::write_site(reinterpret_cast<std::uintptr_t>(site), want, expect) ? 1 : 0;
#endif
}
__declspec(dllexport) void* __cdecl m_dispatcher() { return reinterpret_cast<void*>(&uihook_detail::dispatch); }
__declspec(dllexport) void* __cdecl m_bus() { return g_bus; }
__declspec(dllexport) int __cdecl m_slot() { return g_slot; }
__declspec(dllexport) int __cdecl m_rev() {
#ifdef HOOKMOD_ABI1
    return 0;
#else
    return UIHOOK_REV;
#endif
}
__declspec(dllexport) int __cdecl m_state() {
#ifdef HOOKMOD_ABI1
    return -1;
#else
    return uihook_state(g_bus);
#endif
}
__declspec(dllexport) char const* __cdecl m_layout() {
#ifdef HOOKMOD_ABI1
    g_layout[0] = 0;
#else
    uihook_layout_text(g_layout, sizeof(g_layout));
#endif
    return g_layout;
}
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) {
#ifndef HOOKMOD_NO_DETACH
        uihook_unregister(g_bus, g_slot, false);
        g_slot = -1;
#endif
    }
    return TRUE;
}
