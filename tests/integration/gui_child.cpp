/*
 * GUI test child. Creates a top-level window and runs a message loop.
 *
 * Usage: wk_gui_child.exe <marker_file> <ready_file> [refuse | hidden | hidden-refuse | hidden-slow | windowless |
 *        ctrl-handler | owned | message-only]
 *   On WM_CLOSE it writes "close" to the marker and destroys its window, so it exits with 0.
 *   With "refuse" it ignores WM_CLOSE and keeps running, like an app with an unsaved-changes prompt; it writes
 *   "refused" to <marker_file>.refused, so a test can see that the request came.
 *   With "hidden" its window is never shown, like a tray app's: it agrees to WM_QUERYENDSESSION and on
 *   WM_ENDSESSION (TRUE) writes "endsession" and exits. "hidden-refuse" answers FALSE and stays.
 *   "hidden-slow" has two hidden windows: one agrees, the other answers only after 6 s (too late).
 *   "windowless" has no window, only a message loop: when the loop ends (WM_QUIT) it writes "quit" and exits.
 *   "ctrl-handler" registers a Ctrl handler, as Electron or a Python signal handler does: on a console event it
 *   writes "ctrl <event>" and exits with 0. Without it, a console event ends this GUI program at once.
 *   "owned" keeps its main window hidden and shows only a window that main window owns, like a lone dialog.
 *   "message-only" has only a message-only window (HWND_MESSAGE), which isn't a window for SIGTERM: when its loop
 *   ends (WM_QUIT) it writes "quit" and exits.
 *   The ready file gets this process's PID once its window (or, windowless, its message queue) exists.
 */
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

const wchar_t kClassName[] = L"WkGuiChild";
wchar_t g_marker[MAX_PATH];
bool g_refuse = false;
bool g_hidden = false;
bool g_slow = false;

void write_text(const wchar_t* path, const char* text) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(file);
}

BOOL WINAPI ctrl_handler(DWORD event) {
    char text[32];
    std::snprintf(text, sizeof(text), "ctrl %lu", event);
    write_text(g_marker, text);
    ExitProcess(0);
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_CLOSE:
            if (g_refuse) {
                write_text((std::wstring(g_marker) + L".refused").c_str(), "refused");
                return 0;
            }
            write_text(g_marker, "close");
            DestroyWindow(window);
            return 0;
        case WM_QUERYENDSESSION:
            if (g_slow && GetWindowLongPtrW(window, GWLP_USERDATA) == 1) {
                Sleep(6000);
            }
            return g_refuse ? FALSE : TRUE;
        case WM_ENDSESSION:
            if (wparam != FALSE && (lparam & ENDSESSION_CLOSEAPP) != 0) {
                write_text(g_marker, "endsession");
                DestroyWindow(window);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wparam, lparam);
    }
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc < 3) {
        return 2;
    }
    lstrcpynW(g_marker, argv[1], MAX_PATH);
    const wchar_t* mode = argc >= 4 ? argv[3] : L"";
    g_refuse = lstrcmpW(mode, L"refuse") == 0 || lstrcmpW(mode, L"hidden-refuse") == 0;
    g_slow = lstrcmpW(mode, L"hidden-slow") == 0;
    const bool owned = lstrcmpW(mode, L"owned") == 0;
    const bool message_only = lstrcmpW(mode, L"message-only") == 0;
    g_hidden = g_slow || owned || lstrcmpW(mode, L"hidden") == 0 || lstrcmpW(mode, L"hidden-refuse") == 0;
    if (lstrcmpW(mode, L"ctrl-handler") == 0) {
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
    }
    if (lstrcmpW(mode, L"windowless") == 0) {
        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE); /* the thread's message queue, before the PID is out */
        char pid_text[32];
        std::snprintf(pid_text, sizeof(pid_text), "%lu", GetCurrentProcessId());
        write_text(argv[2], pid_text);
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            DispatchMessageW(&message);
        }
        write_text(g_marker, "quit");
        return 0;
    }

    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = kClassName;
    if (!RegisterClassW(&cls)) {
        return 3;
    }

    /* Shown, like a real app's window: the SIGTERM path only closes visible, unowned windows. */
    HWND window = CreateWindowExW(0, kClassName, L"wk-gui-child", message_only ? 0 : WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                  CW_USEDEFAULT, 200, 100, message_only ? HWND_MESSAGE : nullptr, nullptr,
                                  cls.hInstance, nullptr);
    if (window == nullptr) {
        return 4;
    }
    if (!g_hidden && !message_only) {
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    if (owned) {
        HWND dialog = CreateWindowExW(0, kClassName, L"wk-gui-child-dialog", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                      CW_USEDEFAULT, 200, 100, window, nullptr, cls.hInstance, nullptr);
        if (dialog == nullptr) {
            return 4;
        }
        ShowWindow(dialog, SW_SHOWNOACTIVATE);
    }
    if (g_slow) {
        HWND slow = CreateWindowExW(0, kClassName, L"wk-gui-child-slow", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                    CW_USEDEFAULT, 200, 100, nullptr, nullptr, cls.hInstance, nullptr);
        if (slow == nullptr) {
            return 4;
        }
        SetWindowLongPtrW(slow, GWLP_USERDATA, 1);
    }

    char pid_text[32];
    std::snprintf(pid_text, sizeof(pid_text), "%lu", GetCurrentProcessId());
    write_text(argv[2], pid_text);

    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (message_only) {
        write_text(g_marker, "quit");
    }
    return 0;
}
