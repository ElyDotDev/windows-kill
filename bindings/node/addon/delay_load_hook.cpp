/*
 * The addon imports the Node-API functions from "node.exe" (the import library is made from
 * node-api-headers' node_api.def) and loads them late (/DELAYLOAD:node.exe). This hook answers that
 * load with the process's own executable, so the addon works in any program that provides Node-API,
 * whatever its .exe is called: node.exe, electron.exe, an app built with Electron, Bun.
 */
#include <windows.h>

#include <delayimp.h>

#include <cstring>

namespace {

FARPROC WINAPI load_host_exe(unsigned event, PDelayLoadInfo info) {
    if (event == dliNotePreLoadLibrary && _stricmp(info->szDll, "node.exe") == 0) {
        return reinterpret_cast<FARPROC>(GetModuleHandleW(nullptr));
    }
    return nullptr;
}

} // namespace

extern "C" const PfnDliHook __pfnDliNotifyHook2 = load_host_exe;
