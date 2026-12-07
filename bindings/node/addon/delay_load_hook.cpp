/*
 * The addon imports the Node-API functions from "node.exe" (the import library is made from
 * node-api-headers' node_api.def) and loads them late (/DELAYLOAD:node.exe). This hook answers that
 * load with the module that provides Node-API: libnode.dll where Node is built as a DLL, otherwise the
 * process's own executable, whatever it is called: node.exe, electron.exe, an app built with Electron.
 */
#include <windows.h>

#include <delayimp.h>

#include <cstring>

namespace {

FARPROC WINAPI load_host_exe(unsigned event, PDelayLoadInfo info) {
    if (event == dliNotePreLoadLibrary && _stricmp(info->szDll, "node.exe") == 0) {
        /* Node built as a DLL (vcbuild dll) exports Node-API from libnode.dll, not from the .exe. */
        const HMODULE host = GetModuleHandleW(L"libnode.dll");
        return reinterpret_cast<FARPROC>(host != nullptr ? host : GetModuleHandleW(nullptr));
    }
    return nullptr;
}

} // namespace

extern "C" const PfnDliHook __pfnDliNotifyHook2 = load_host_exe;
