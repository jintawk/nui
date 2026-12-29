// BagdemoModule.cpp - the native side of the bagdemo addon. Everything else is the nui library.
#include <windows.h>

#include "host.hpp"

namespace {
nui::HostConfig const kConfig {"bagdemo", "1.0.0"};    // the name in status() (15 characters at most), version()
}  // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_DETACH) nui::host_detach();
    return TRUE;
}

// the name after luaopen_ is the DLL's file name without .dll, and what Lua passes to require()
extern "C" __declspec(dllexport) int __cdecl luaopen__bagdemo(lua_State* L) {
    return nui::host_open(L, kConfig);
}
