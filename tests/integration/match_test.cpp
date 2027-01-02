/*
 * The command line's searches (--name, --port, --path, --directory, --command-line, --all) and PIDs from stdin (-), on
 * processes this test starts: copies of itself with names of their own, which only sleep, or listen on a TCP port. They
 * are ended with -SIGKILL --allow-terminate, so no console is involved. Windows only.
 *
 * Then, where Git Bash is installed, the hole in the "never an ancestor" rule that it opens: a copy of this test (the
 * "agent", as an AI agent's node.exe would be) runs a Git Bash script, which runs windows-kill -0 --name=<the agent's
 * name>, which sends nothing:
 *   - started by bash directly: every parent is alive, so the agent is a known ancestor: refused, protected-match;
 *   - started through `env bash -c`, as npm's `#!/usr/bin/env bash` wrapper is: the MSYS2 bash's Windows parent has
 *     exited, so the agent can't be told from any process: refused, ancestors-unknown, unless the walk still reached
 *     the agent (then protected-match), which says the hole didn't open;
 *   - the same with --allow-unknown-ancestors: the search finds the agent itself, which shows the hole.
 * And what a search finds of an MSYS2 program: Git Bash's sleep.exe by its name, its folder and its command line.
 *
 * And --env: targets that inherit a variable of this run's (see test_environment), a 32-bit one too where the x64 test
 * is given a 32-bit wk_tree_node.exe.
 *
 * Usage: wk_match_test.exe <windows-kill.exe> <scratch dir> <wk_gui_child.exe> [32-bit wk_tree_node.exe]
 *        wk_match_test.exe --child <ready file> [listen]   (a target: writes "<pid> <port>", sleeps 60 s)
 *        wk_match_test.exe --agent <bash.exe> <script> <arguments...>   (runs bash, returns its exit code)
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "test_support.hpp"

using namespace wk_test;

namespace {

std::wstring g_cli;
std::wstring g_dir;
std::wstring g_self;
Job* g_job = nullptr;

int child_main(const wchar_t* ready, bool listen_tcp) {
    unsigned port = 0;
    SOCKET s = INVALID_SOCKET;
    if (listen_tcp) {
        WSADATA data{};
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int size = sizeof(address);
        s = WSAStartup(MAKEWORD(2, 2), &data) == 0 ? socket(AF_INET, SOCK_STREAM, IPPROTO_TCP) : INVALID_SOCKET;
        if (s == INVALID_SOCKET || bind(s, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(s, 1) != 0 || getsockname(s, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
            return 2;
        }
        port = ntohs(address.sin_port);
    }
    char text[64];
    const int length = std::snprintf(text, sizeof(text), "%lu %u", GetCurrentProcessId(), port);
    const HANDLE file = CreateFileW(ready, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
    CloseHandle(file);
    Sleep(60000);
    return 3;
}

int agent_main(int argc, wchar_t* argv[]) {
    std::wstring command = L"\"" + std::wstring(argv[2]) + L"\"";
    for (int i = 3; i < argc; ++i) {
        command += L" \"" + std::wstring(argv[i]) + L"\"";
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(argv[2], command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &info)) {
        return 120;
    }
    WaitForSingleObject(info.hProcess, 60000);
    DWORD code = 121;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return static_cast<int>(code);
}

std::string read_text(const std::wstring& path) {
    std::string text;
    const HANDLE file =
        CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return text;
    }
    char buffer[4096];
    DWORD got = 0;
    while (ReadFile(file, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
        text.append(buffer, got);
    }
    CloseHandle(file);
    return text;
}

/* A target: a copy of this test at `exe`, in the job. `pid` and `port` from its ready file. */
struct Target {
    Child child;
    DWORD pid = 0;
    unsigned port = 0;
};

bool start_target(const std::wstring& exe, const std::wstring& extra, Target& t, bool listen_tcp = false,
                  DWORD flags = 0) {
    static int n = 0;
    const std::wstring ready = g_dir + L"\\ready" + std::to_wstring(n++) + L".txt";
    if (!g_job->start(exe, L"--child \"" + ready + L"\"" + (listen_tcp ? L" listen" : L"") + L" " + extra, flags,
                      t.child)) {
        std::fprintf(stderr, "could not start %ls\n", exe.c_str());
        return false;
    }
    for (int i = 0; i < 300; ++i) {
        const std::string text = read_text(ready);
        if (!text.empty()) {
            t.pid = std::strtoul(text.c_str(), nullptr, 10);
            t.port = static_cast<unsigned>(std::strtoul(text.c_str() + text.find(' ') + 1, nullptr, 10));
            return t.pid == t.child.info.dwProcessId;
        }
        Sleep(50);
    }
    return false;
}

/* Runs the CLI with `args`, `in` as its stdin; its output in `out`. Returns its exit code (-1 on a timeout). */
/* windows-kill with `args`, its output in `out`; with `through_cmd`, run by cmd /c, whose command line has them too. */
long run_cli(const std::wstring& args, std::string& out, const std::string& in = "", bool through_cmd = false) {
    static int n = 0;
    const std::wstring out_path = g_dir + L"\\out" + std::to_wstring(n) + L".txt";
    const std::wstring in_path = g_dir + L"\\in" + std::to_wstring(n++) + L".txt";
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE input = CreateFileW(in_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    WriteFile(input, in.data(), static_cast<DWORD>(in.size()), &written, nullptr);
    CloseHandle(input);
    input = CreateFileW(in_path.c_str(), GENERIC_READ, FILE_SHARE_READ, &inherit, OPEN_EXISTING, 0, nullptr);
    const HANDLE output =
        CreateFileW(out_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, 0, nullptr);
    std::wstring program = g_cli;
    std::wstring command = L"\"" + g_cli + L"\" " + args;
    if (through_cmd) {
        wchar_t system[MAX_PATH];
        const UINT length = GetSystemDirectoryW(system, MAX_PATH);
        program = std::wstring(system, length < MAX_PATH ? length : 0) + L"\\cmd.exe";
        command = L"\"" + program + L"\" /d /c \"" + command + L"\"";
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = output;
    startup.hStdError = output;
    PROCESS_INFORMATION info{};
    const BOOL started = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, nullptr, &startup, &info);
    CloseHandle(input);
    CloseHandle(output);
    if (!started) {
        return -2;
    }
    DWORD code = 0;
    const bool exited = WaitForSingleObject(info.hProcess, 30000) == WAIT_OBJECT_0;
    if (!exited) {
        TerminateProcess(info.hProcess, 1);
    }
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    out = read_text(out_path);
    std::printf("windows-kill %ls -> %ld\n%s\n", args.c_str(), exited ? static_cast<long>(code) : -1L, out.c_str());
    return exited ? static_cast<long>(code) : -1;
}

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

bool ended(Target& t) {
    return WaitForSingleObject(t.child.info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0;
}

bool running(Target& t) {
    return WaitForSingleObject(t.child.info.hProcess, 0) == WAIT_TIMEOUT;
}

/* A copy of `from` (this test, by default) named `name` in `folder`; "" if it couldn't be made. */
std::wstring copy_of_self(const std::wstring& folder, const std::wstring& name, const std::wstring& from = g_self) {
    CreateDirectoryW(folder.c_str(), nullptr);
    const std::wstring path = folder + L"\\" + name;
    return CopyFileW(from.c_str(), path.c_str(), FALSE) ? path : std::wstring();
}

std::wstring quoted(const std::wstring& text) {
    return L"\"" + text + L"\"";
}

const std::wstring kKill = L"-SIGKILL --allow-terminate ";

void test_searches(const std::wstring& tag) {
    const std::wstring name = L"wkm" + tag + L".exe";
    const std::wstring top = copy_of_self(g_dir + L"\\app", name);
    const std::wstring below = copy_of_self(g_dir + L"\\app\\bin", name);
    const std::wstring beside = copy_of_self(g_dir + L"\\app2", name); /* C:\App2 next to C:\App */
    CHECK(!top.empty() && !below.empty() && !beside.empty());
    std::string out;

    /* No match: exit 3; a search and a PID together: a usage error. */
    CHECK(run_cli(kKill + L"--name=wk-none-" + tag + L".exe", out) == 3 && has(out, "no process matches"));
    CHECK(run_cli(kKill + L"--name=wk-none-" + tag + L".exe --json", out) == 3 &&
          has(out, "\"list_status\":\"no-such-process\"") && has(out, "\"ok\":false"));

    /* --name: one process, ended. */
    Target a;
    CHECK(start_target(top, L"", a));
    CHECK(run_cli(kKill + L"--name=" + name, out) == 0 && has(out, "Signal sent successfully"));
    CHECK(ended(a));

    /* Two: refused without --all, with their PIDs; with --all, both, in one JSON object. */
    Target b;
    Target c;
    CHECK(start_target(top, L"", b) && start_target(below, L"", c));
    CHECK(run_cli(kKill + L"--name=" + name, out) == 9 && has(out, "2 processes match") &&
          has(out, std::to_string(b.pid)) && has(out, std::to_string(c.pid)));
    CHECK(run_cli(kKill + L"--name=" + name + L" --json", out) == 9 &&
          has(out, "\"list_status\":\"several-matches\"") && has(out, "\"ok\":false"));
    CHECK(running(b) && running(c));
    CHECK(run_cli(kKill + L"--name=" + name + L" --all --json", out) == 0 && has(out, "\"list_status\":\"ok\"") &&
          has(out, "\"results\":[{") && has(out, "\"ok\":true}"));
    CHECK(ended(b) && ended(c));

    /* --path: that file only; --directory: at any depth below, never the folder whose name only begins the same. */
    Target d;
    Target e;
    Target f;
    CHECK(start_target(top, L"", d) && start_target(below, L"", e) && start_target(beside, L"", f));
    CHECK(run_cli(kKill + L"--tree --path=" + quoted(below), out) == 0 && ended(e)); /* as --tree with a PID */
    CHECK(running(d) && running(f));
    CHECK(run_cli(kKill + L"--directory=" + quoted(g_dir + L"\\app"), out) == 0 && ended(d));
    CHECK(running(f));

    /* --command-line, with --name: every option must match. */
    Target g;
    const std::wstring token = L"wk-token-" + tag;
    CHECK(start_target(beside, token, g));
    CHECK(run_cli(kKill + L"--command-line=" + token + L" --name=wk-other.exe", out) == 3);
    CHECK(run_cli(kKill + L"--command-line=" + token + L" --name=" + name, out) == 0 && ended(g));

    /* --command-line alone: the text is in windows-kill's own command line, and in that of cmd /c, which runs it. Both
       are skipped, so the target is the one match: no refusal, and --all isn't needed. */
    Target alone;
    const std::wstring alone_token = token + L"-alone";
    CHECK(start_target(beside, alone_token, alone));
    CHECK(run_cli(kKill + L"--command-line=" + alone_token, out) == 0 && ended(alone));
    Target by_cmd;
    const std::wstring cmd_token = token + L"-cmd";
    CHECK(start_target(beside, cmd_token, by_cmd));
    CHECK(run_cli(kKill + L"--command-line=" + cmd_token + L" --json", out, "", true) == 0 &&
          has(out, "\"matches\":[" + std::to_string(by_cmd.pid) + "]") && ended(by_cmd));

    /* --port: the process that listens on it. */
    Target h;
    CHECK(start_target(beside, L"", h, true) && h.port != 0);
    CHECK(run_cli(kKill + L"--wait=5000 --port=" + std::to_wstring(h.port), out) == 0 && ended(h));

    /* -0 with a search sends nothing, and says which processes are there. */
    CHECK(running(f));
    CHECK(run_cli(L"-0 --name=" + name + L" --json", out) == 0 && has(out, "\"matches\":[" + std::to_string(f.pid)));
    CHECK(running(f));
    /* Each result's details, after the fields it always had: this test started the target, so they are its own. */
    HANDLE own = nullptr;
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &own) != FALSE);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    CHECK(GetTokenInformation(own, TokenElevation, &elevation, sizeof(elevation), &size) != FALSE);
    CloseHandle(own);
    DWORD session = 0;
    CHECK(ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE);
    FILETIME created{};
    FILETIME unused{};
    SYSTEMTIME utc{};
    CHECK(GetProcessTimes(f.child.info.hProcess, &created, &unused, &unused, &unused) != FALSE &&
          FileTimeToSystemTime(&created, &utc) != FALSE);
    char started[64];
    std::snprintf(started, sizeof(started), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", utc.wYear, utc.wMonth, utc.wDay,
                  utc.wHour, utc.wMinute, utc.wSecond, utc.wMilliseconds);
    CHECK(has(out, "\"forced\":false,\"machine\":") && has(out, ",\"program\":\"console\",\"elevated\":"));
    CHECK(has(out, std::string("\"elevated\":") + (elevation.TokenIsElevated != 0 ? "true" : "false") +
                       ",\"session\":" + std::to_string(session) + ",\"started\":\"" + started +
                       "\",\"parent_pid\":" + std::to_string(GetCurrentProcessId()) + ",\"path\":\""));
    CHECK(has(out, "\\u005c" + std::string(name.begin(), name.end()) + "\"}]"));
    /* The other forms of -0 keep the fields they had: one PID, and PIDs from stdin. */
    CHECK(run_cli(L"-0 --json " + std::to_wstring(f.pid), out) == 0 && has(out, "\"forced\":false}"));
    CHECK(run_cli(L"-0 --json -", out, std::to_string(f.pid)) == 0 && has(out, "\"forced\":false}]"));

    /* --pids: the PIDs alone, one per line; --quiet: nothing, and the same exit code, also for a send. */
    Target second;
    CHECK(start_target(beside, L"", second));
    const auto listed = [&out](const Target& t) {
        return has("\n" + out, "\n" + std::to_string(t.pid) + "\r\n");
    };
    CHECK(run_cli(L"-0 --pids --all --name=" + name, out) == 0 && listed(f) && listed(second) &&
          out.find_first_not_of("0123456789\r\n") == std::string::npos);
    CHECK(run_cli(L"-0 --pids --name=" + name, out) == 9 && has(out, "2 processes match") && !listed(f));
    CHECK(run_cli(L"-0 --quiet --name=" + name, out) == 9 && out.empty());
    CHECK(run_cli(L"-0 --quiet --all --name=" + name, out) == 0 && out.empty());
    CHECK(running(f) && running(second));
    CHECK(run_cli(kKill + L"--quiet --wait=5000 " + std::to_wstring(second.pid), out) == 0 && out.empty() &&
          ended(second));
    CHECK(start_target(beside, L"", second));
    CHECK(run_cli(kKill + L"--quiet --tree " + std::to_wstring(second.pid), out) == 0 && out.empty() && ended(second));
    CHECK(start_target(top, L"", second));
    CHECK(run_cli(kKill + L"--quiet --path=" + quoted(top), out) == 0 && out.empty() && ended(second));

    /* -: PIDs from stdin, several taken. */
    Target i;
    CHECK(start_target(beside, L"", i));
    /* --ok-if-missing: a PID no process has doesn't count, but another failure does, also after it: -SIGKILL without
       --allow-terminate is refused (6). --json's "ok" is as without it, and several matches are still refused. */
    const std::string gone = "4294967292 ";
    const std::wstring ok = L"--ok-if-missing ";
    CHECK(run_cli(L"-SIGKILL -", out, gone + std::to_string(i.pid)) == 3);
    CHECK(run_cli(L"-SIGKILL " + ok + L"-", out, gone + std::to_string(i.pid)) == 6 && has(out, "Pid doesn't exist"));
    CHECK(run_cli(kKill + ok + L"-", out, gone) == 0 && has(out, "Pid doesn't exist"));
    CHECK(run_cli(kKill + ok + L"--name=" + name, out) == 9);
    CHECK(running(f) && running(i));
    Target j;
    CHECK(start_target(beside, L"", j));
    CHECK(run_cli(kKill + ok + L"--json -", out, gone + std::to_string(j.pid)) == 0 && has(out, "],\"ok\":false}") &&
          ended(j));
    CHECK(run_cli(kKill + L"-", out, std::to_string(f.pid) + "\r\n " + std::to_string(i.pid) + "\n") == 0);
    CHECK(ended(f) && ended(i));
    CHECK(run_cli(kKill + L"-", out, "12x4\n") == 1 && has(out, "Invalid pid on stdin: each must be"));
    CHECK(run_cli(kKill + L"-", out, " \n") == 1 && has(out, "No pid on stdin"));
    /* -0 throughout: nothing is sent even if a limit failed. A word of 11 digits or more is refused, however long; so
       is a 65537th PID. */
    CHECK(run_cli(L"-0 -", out, "00000000004\n") == 1 && has(out, "Invalid pid on stdin: each must be"));
    CHECK(run_cli(L"-0 -", out, std::string(1000000, '4') + "\n") == 1 && has(out, "Invalid pid on stdin"));
    std::string many;
    for (unsigned pid = 4; pid <= 4 * 65537; pid += 4) {
        many += std::to_string(pid) + "\n";
    }
    CHECK(run_cli(L"-0 -", out, many) == 1 && has(out, "Too many pids on stdin: at most 65536"));
    CHECK(run_cli(L"-0 -", out, "2147483632\n") == 3); /* no such process: its exit code; -0 sends nothing */
    /* This test started windows-kill: a PID on stdin that is its ancestor is refused. -0, so that nothing would be sent
       even if it weren't. */
    CHECK(run_cli(L"-0 -", out, std::to_string(GetCurrentProcessId()) + "\n") == 9 &&
          has(out, "windows-kill itself, a program that started it"));
}

/* Ends `t`, one of this test's targets, after `ms`: long enough for windows-kill to have opened it and be waiting. */
std::thread end_later(const Target& t, DWORD ms) {
    return std::thread([process = t.child.info.hProcess, ms] {
        Sleep(ms);
        TerminateProcess(process, 0);
    });
}

/* -0 --wait: one PID, a search and PIDs from stdin, that exit within the wait or don't. Nothing is sent. */
void test_exit_wait(const std::wstring& tag) {
    const std::wstring name = L"wke" + tag + L".exe";
    const std::wstring exe = copy_of_self(g_dir + L"\\exits", name);
    CHECK(!exe.empty());
    Target a;
    Target b;
    CHECK(start_target(exe, L"", a) && start_target(exe, L"", b));
    const std::string pid_a = std::to_string(a.pid);
    const std::string pid_b = std::to_string(b.pid);
    const std::string both = pid_a + "\n" + pid_b + "\n";
    std::string out;

    /* Still running: 8, one wait for them all, and they go on. */
    CHECK(run_cli(L"-0 --wait=300 " + std::to_wstring(a.pid), out) == 8 &&
          has(out, "Process " + pid_a + " is still running after 300 ms."));
    CHECK(run_cli(L"-0 --wait=0 --json " + std::to_wstring(a.pid), out) == 8 && has(out, "{\"ok\":true,") &&
          has(out, "\"signal\":\"0\"") && has(out, "\"exited\":false,\"forced\":false}"));
    CHECK(run_cli(L"-0 --wait=0 --quiet " + std::to_wstring(a.pid), out) == 8 && out.empty());
    CHECK(run_cli(L"-0 --wait=100 --name=" + name, out) == 9 && has(out, "2 processes match"));
    ULONGLONG began = GetTickCount64();
    CHECK(run_cli(L"-0 --wait=3s --all --name=" + name, out) == 8);
    const ULONGLONG took = GetTickCount64() - began;
    CHECK(took >= 2900 && took < 5900); /* one each would be 6 s */
    CHECK(run_cli(L"-0 --wait=100 -", out, both) == 8);
    CHECK(running(a) && running(b));

    /* One of the two exits during the wait: both are told apart, with a search's details read before it. */
    std::thread ends = end_later(b, 2000);
    CHECK(run_cli(L"-0 --wait=5s --all --json --name=" + name, out) == 8 && has(out, "],\"ok\":false}"));
    ends.join();
    const auto entry = [&out](const std::string& pid) {
        const std::size_t at = out.find("\"pid\":" + pid + ",");
        return at == std::string::npos ? std::string() : out.substr(at, out.find('}', at) - at);
    };
    CHECK(has(entry(pid_a), "\"exited\":false") && has(entry(pid_b), "\"exited\":true"));
    CHECK(has(entry(pid_b), "\"path\":\"") && has(entry(pid_b), "\"parent_pid\":"));

    /* All exit within the wait: 0. PIDs from stdin: one that is gone already is 3, as -0 says, and the other waited
     * for.
     */
    ends = end_later(a, 3000);
    began = GetTickCount64();
    CHECK(run_cli(L"-0 --wait=25s " + std::to_wstring(a.pid), out) == 0 &&
          has(out, "Process " + pid_a + " has exited."));
    CHECK(GetTickCount64() - began < 20000);
    ends.join();
    Target c;
    CHECK(start_target(exe, L"", c));
    ends = end_later(c, 3000);
    CHECK(run_cli(L"-0 --wait=25s --name=" + name, out) == 0 && has(out, " has exited."));
    ends.join();
    Target d;
    CHECK(start_target(exe, L"", d));
    ends = end_later(d, 3000);
    CHECK(run_cli(L"-0 --wait=25s -", out, std::to_string(d.pid) + " " + pid_a) == 3 &&
          has(out, "Process " + std::to_string(d.pid) + " has exited.") && has(out, "Pid doesn't exist"));
    ends.join();
}

/*
 * A search's sends are wk_send_matching's: every match is sent the signal first, then one wait for them all, so
 * --all --wait with three matches takes about one wait, not three. The targets are copies of wk_gui_child that refuse
 * WM_CLOSE: -SIGTERM is asked and they stay, so each wait runs to its end. Before, each match had its own wait in turn.
 * Without --all, the PIDs the refusal names are those of that one search, with nothing sent to them.
 */
void test_one_wait(const std::wstring& tag, const std::wstring& gui_child) {
    const std::wstring name = L"wkw" + tag + L".exe";
    const std::wstring exe = copy_of_self(g_dir + L"\\slow", name, gui_child);
    CHECK(!exe.empty());
    constexpr int kCount = 3;
    Child kids[kCount];
    DWORD pids[kCount] = {};
    std::wstring markers[kCount];
    for (int i = 0; i < kCount; ++i) {
        markers[i] = g_dir + L"\\slow\\marker" + std::to_wstring(i) + L".txt";
        const std::wstring ready = g_dir + L"\\slow\\ready" + std::to_wstring(i) + L".txt";
        CHECK(g_job->start(exe, quoted(markers[i]) + L" " + quoted(ready) + L" refuse", 0, kids[i]) &&
              read_pid(ready, kReadyTimeoutMs, pids[i]));
    }
    const auto refused = [&](int i) { /* the child saw WM_CLOSE */
                                      return GetFileAttributesW((markers[i] + L".refused").c_str()) !=
                                             INVALID_FILE_ATTRIBUTES;
    };
    std::string out;

    CHECK(run_cli(L"-SIGTERM --name=" + name + L" --json", out) == 9 &&
          has(out, "\"list_status\":\"several-matches\"") && has(out, "\"results\":[],\"ok\":false}"));
    CHECK(run_cli(L"-SIGTERM --name=" + name, out) == 9 && has(out, "Error: 3 processes match:"));
    for (int i = 0; i < kCount; ++i) {
        CHECK(has(out, " " + std::to_string(pids[i])) && !refused(i));
    }
    /* -0 sends nothing, so it keeps the command line's own search: the same refusal and PIDs. */
    CHECK(run_cli(L"-0 --name=" + name, out) == 9 && has(out, "Error: 3 processes match:"));
    for (int i = 0; i < kCount; ++i) {
        CHECK(has(out, " " + std::to_string(pids[i])));
    }

    ULONGLONG began = GetTickCount64();
    CHECK(run_cli(L"-SIGTERM --name=" + name + L" --all --wait=3000", out) == 8);
    ULONGLONG took = GetTickCount64() - began;
    std::printf("--all --wait=3000 with %d matches took %llu ms\n", kCount, took);
    CHECK(took >= 2900 && took < 6000); /* one wait; one per match would be 9 s */
    for (int i = 0; i < kCount; ++i) {
        const std::string pid = std::to_string(pids[i]);
        CHECK(has(out, "Signal sent successfully (the app may still refuse). type: SIGTERM | pid: " + pid + " |"));
        CHECK(has(out, "Process " + pid + " is still running after 3000 ms."));
        CHECK(refused(i) && WaitForSingleObject(kids[i].info.hProcess, 0) == WAIT_TIMEOUT);
    }

    /* --force-after: every one still running at the one deadline is ended. */
    began = GetTickCount64();
    CHECK(run_cli(L"-SIGTERM --name=" + name + L" --all --force-after=2000 --json", out) == 0 &&
          has(out, "\"list_status\":\"ok\"") && has(out, "],\"ok\":true}"));
    took = GetTickCount64() - began;
    std::printf("--all --force-after=2000 with %d matches took %llu ms\n", kCount, took);
    CHECK(took >= 1900 && took < 4000); /* one per match would be 6 s */
    for (int i = 0; i < kCount; ++i) {
        CHECK(has(out, "\"pid\":" + std::to_string(pids[i]) + ",\"signal\":\"SIGTERM\""));
        CHECK(WaitForSingleObject(kids[i].info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0);
    }
}

/*
 * --escalate with a search: each step to every match, then one wait for them all. TERM can't be sent with these methods
 * (recorded, and the next step at once); BREAK ends them, and KILL is never needed.
 */
void test_escalate(const std::wstring& tag) {
    const std::wstring name = L"wks" + tag + L".exe";
    const std::wstring exe = copy_of_self(g_dir + L"\\steps", name);
    CHECK(!exe.empty());
    Target a;
    Target b;
    CHECK(start_target(exe, L"", a, false, CREATE_NO_WINDOW) && start_target(exe, L"", b, false, CREATE_NO_WINDOW));
    std::string out;
    const std::wstring steps =
        L"--escalate=TERM:20s,BREAK:15s,KILL --allow-terminate --method=kernel32,terminate --name=" + name;
    CHECK(run_cli(steps, out) == 9 && has(out, "2 processes match") && running(a) && running(b));
    const ULONGLONG began = GetTickCount64();
    CHECK(run_cli(steps + L" --all --json", out) == 0 && has(out, "],\"ok\":true}"));
    CHECK(GetTickCount64() - began < 18000);
    CHECK(ended(a) && ended(b));
    CHECK(has(out, "\"signal\":\"SIGTERM\"") && has(out, "\"ended_by\":\"SIGBREAK\"") && !has(out, "SIGKILL"));
    for (const Target& t : {a, b}) {
        CHECK(has(out, "\"pid\":" + std::to_string(t.pid) + ",\"signal\":\"SIGBREAK\""));
    }

    /* PIDs from stdin: one that no process has keeps its code, and the other is still ended. */
    Target c;
    CHECK(start_target(exe, L"", c));
    CHECK(run_cli(L"--escalate=KILL --allow-terminate --json -", out, std::to_string(c.pid) + " 4294967292") == 3 &&
          out.find("{\"ok\":true") < out.find("{\"ok\":false") && has(out, "\"ended_by\":null,\"steps\":[]") &&
          has(out, "],\"ok\":false}"));
    CHECK(ended(c));
}

/* Git Bash's bash.exe, or "" without it. */
std::wstring git_bash() {
    /* ProgramW6432 first: a 32-bit test's ProgramFiles is Program Files (x86). */
    for (const wchar_t* variable : {L"ProgramW6432", L"ProgramFiles"}) {
        wchar_t folder[MAX_PATH];
        const DWORD length = GetEnvironmentVariableW(variable, folder, MAX_PATH);
        const std::wstring bash = std::wstring(folder, length < MAX_PATH ? length : 0) + L"\\Git\\usr\\bin\\bash.exe";
        if (length > 0 && length < MAX_PATH && GetFileAttributesW(bash.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return bash;
        }
    }
    return L"";
}

std::wstring forward(std::wstring path) {
    for (wchar_t& ch : path) {
        ch = ch == L'\\' ? L'/' : ch;
    }
    return path;
}

void test_git_bash(const std::wstring& tag) {
    const std::wstring bash = git_bash();
    if (bash.empty()) {
        std::printf("Git Bash ... skipped: not installed\n");
        return;
    }
    const std::wstring name = L"wkagent" + tag + L".exe";
    const std::wstring agent = copy_of_self(g_dir + L"\\agent", name);
    const std::wstring out = forward(g_dir + L"\\bash");
    /* Git's own tools first: CI's MinGW job runs from an MSYS2 shell, whose PATH has MSYS2's. */
    const char* script =
        "PATH=\"/usr/bin:$PATH\"\n"
        "cli=\"$1\"; name=\"$2\"; out=\"$3\"\n"
        "n=\"1$RANDOM$RANDOM\"; sleep \"$n\" & echo \"$n $!\" > \"$out.sleep\"\n"
        "\"$cli\" -0 --name=\"$name\" --json > \"$out.direct\" 2>&1; echo \" exit=$?\" >> \"$out.direct\"\n"
        "env bash -c 'sleep 2; \"$1\" -0 --name=\"$2\" --json; echo \" exit=$?\"' sh \"$cli\" \"$name\" > "
        "\"$out.env\" 2>&1\n"
        "env bash -c 'sleep 2; \"$1\" -0 --name=\"$2\" --allow-unknown-ancestors --json; echo \" exit=$?\"' sh "
        "\"$cli\" \"$name\" > \"$out.allowed\" 2>&1\n";
    const std::wstring script_path = g_dir + L"\\match.sh";
    const HANDLE file = CreateFileW(script_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD written = 0;
    WriteFile(file, script, static_cast<DWORD>(std::strlen(script)), &written, nullptr);
    CloseHandle(file);

    Child run;
    CHECK(!agent.empty() && g_job->start(agent,
                                         L"--agent " + quoted(bash) + L" " + quoted(forward(script_path)) + L" " +
                                             quoted(forward(g_cli)) + L" " + quoted(name) + L" " + quoted(out),
                                         0, run));
    const long code = run.started ? wait_for_exit(run, 60000) : -1;
    CHECK(code == 0);
    const std::string agent_pid = std::to_string(run.info.dwProcessId);
    const std::string direct = read_text(g_dir + L"\\bash.direct");
    const std::string via_env = read_text(g_dir + L"\\bash.env");
    const std::string allowed = read_text(g_dir + L"\\bash.allowed");
    std::printf("agent %s\nbash, then windows-kill:\n%s\nenv bash -c, then windows-kill:\n%s\n"
                "the same with --allow-unknown-ancestors:\n%s\n",
                agent_pid.c_str(), direct.c_str(), via_env.c_str(), allowed.c_str());
    CHECK(has(direct, "\"list_status\":\"protected-match\"") && has(direct, "exit=9"));
    const bool hole = has(via_env, "\"list_status\":\"ancestors-unknown\"");
    CHECK((hole || has(via_env, "\"list_status\":\"protected-match\"")) && has(via_env, "exit=9"));
    if (hole) {
        /* Without the refusal, the search would have found the agent itself. */
        CHECK(has(allowed, "\"matches\":[" + agent_pid + "]") && has(allowed, "exit=0"));
    } else {
        CHECK(has(allowed, "\"list_status\":\"protected-match\"") && has(allowed, "exit=9"));
    }
    std::printf("Git Bash: the walk up %s at bash's exited parent\n", hole ? "ended (hole reproduced)" : "did not end");

    /* An MSYS2 program by its name, folder and command line (Git for Windows puts the arguments in it). */
    const std::string sleep = read_text(g_dir + L"\\bash.sleep");
    const std::string seconds = sleep.substr(0, sleep.find(' '));
    const std::wstring wide(seconds.begin(), seconds.end());
    const std::wstring usr_bin = bash.substr(0, bash.find_last_of(L'\\'));
    std::string text;
    CHECK(!seconds.empty() &&
          run_cli(L"-0 --name=sleep.exe --directory=" + quoted(usr_bin) + L" --command-line=" + wide + L" --json",
                  text) == 0 &&
          has(text, "\"matches\":[") && !has(text, "\"matches\":[]"));
    CHECK(run_cli(kKill + L"--name=sleep.exe --command-line=" + wide, text) == 0);
}

/* The PIDs in --json's "matches" list, sorted. */
std::vector<unsigned long> matches_of(const std::string& out) {
    std::vector<unsigned long> pids;
    const std::size_t at = out.find("\"matches\":[");
    if (at == std::string::npos) {
        return pids;
    }
    const char* p = out.c_str() + at + 11;
    while (*p != ']' && *p != '\0') {
        char* end = nullptr;
        const unsigned long pid = std::strtoul(p, &end, 10);
        if (end == p || (*end != ',' && *end != ']')) {
            break; /* no digits, or not a list of numbers */
        }
        pids.push_back(pid);
        p = *end == ',' ? end + 1 : end;
    }
    std::sort(pids.begin(), pids.end());
    return pids;
}

/*
 * --env: targets that inherit a variable of this run's, which this test still has when it runs windows-kill (so
 * windows-kill, its child, has it too: both are skipped, not refused). One runs in a console of its own, whose host
 * has the variable too and is never found; with `x86_node` (a 32-bit wk_tree_node.exe, given to the x64 test), a
 * 32-bit program, read through its 32-bit PEB. Neither the value nor anything else of an environment is printed.
 */
void test_environment(const std::wstring& tag, const wchar_t* x86_node) {
    const std::wstring var = L"WK_MATCH_ENV_" + tag;
    const std::wstring value = L"private-" + tag;
    std::string secret; /* the value as the output would hold it: ASCII */
    for (const wchar_t c : value) {
        secret += static_cast<char>(c);
    }
    std::string out;
    BOOL wow64 = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &wow64) && wow64) {
        /* This 32-bit build on 64-bit Windows: refused, as 64-bit processes can't be read. */
        CHECK(run_cli(L"-0 --env=" + var + L" --json", out) == 7 && has(out, "\"list_status\":\"system\""));
        CHECK(run_cli(L"-0 --env=" + var, out) == 7 && has(out, "a 32-bit windows-kill can't read"));
        return;
    }
    Target a;
    Target b;
    Target c;
    Child x86;
    CHECK(SetEnvironmentVariableW(var.c_str(), L"other"));
    bool ready = start_target(g_self, L"", c);
    CHECK(SetEnvironmentVariableW(var.c_str(), value.c_str()));
    ready = ready && start_target(g_self, L"", a) && start_target(g_self, L"", b, false, CREATE_NEW_CONSOLE);
    unsigned long x86_pid = 0;
    if (ready && x86_node != nullptr && *x86_node != L'\0') {
        ready = g_job->start(x86_node, quoted(g_dir) + L" x86env 0", CREATE_NO_WINDOW, x86);
        for (int i = 0; ready && x86_pid == 0 && i < 300; ++i) {
            x86_pid = std::strtoul(read_text(g_dir + L"\\x86env.ready").c_str(), nullptr, 10);
            Sleep(x86_pid == 0 ? 50 : 0);
        }
        ready = ready && x86_pid == x86.info.dwProcessId;
    }
    CHECK(ready);
    if (!ready) {
        SetEnvironmentVariableW(var.c_str(), nullptr);
        return;
    }
    std::vector<unsigned long> job = {a.pid, b.pid};
    if (x86_pid != 0) {
        job.push_back(x86_pid);
    }
    std::sort(job.begin(), job.end());
    std::vector<unsigned long> any = job;
    any.push_back(c.pid);
    std::sort(any.begin(), any.end());
    const std::wstring by_value = L"--env=" + var + L"=" + value;
    CHECK(run_cli(L"-0 " + by_value + L" --json", out) == 9 && has(out, "\"list_status\":\"several-matches\""));
    CHECK(!has(out, secret));
    CHECK(run_cli(L"-0 " + by_value + L" --all --json", out) == 0 && matches_of(out) == job && !has(out, secret));
    std::wstring lower = var;
    for (wchar_t& ch : lower) {
        ch = static_cast<wchar_t>(ch >= L'A' && ch <= L'Z' ? ch - L'A' + L'a' : ch);
    }
    CHECK(run_cli(L"-0 --env=" + lower + L"=" + value + L" --all --json", out) == 0 && matches_of(out) == job);
    CHECK(run_cli(L"-0 --env=" + var + L"=PRIVATE-" + tag + L" --all --json", out) == 3 && matches_of(out).empty());
    CHECK(run_cli(L"-0 --env=" + var + L" --all --json", out) == 0 && matches_of(out) == any);
    CHECK(run_cli(L"-0 --env=" + var + L"=other --json", out) == 0 &&
          matches_of(out) == std::vector<unsigned long>{c.pid});
    /* This test runs the same program as a and b: skipped, not refused, with --name too. */
    const std::wstring self_name = g_self.substr(g_self.find_last_of(L'\\') + 1);
    std::vector<unsigned long> named = {a.pid, b.pid};
    std::sort(named.begin(), named.end());
    CHECK(run_cli(L"-0 " + by_value + L" --name=" + self_name + L" --all --json", out) == 0 &&
          matches_of(out) == named);
    /* Usage errors don't echo the value either. */
    CHECK(run_cli(L"-0 " + by_value + L" " + by_value, out) == 1 && has(out, "--env can be given once") &&
          !has(out, secret));
    CHECK(run_cli(L"-0 --env==" + value, out) == 1 && has(out, "--env takes NAME") && !has(out, secret));
    CHECK(run_cli(L"-0 --env=" + var + L"=", out) == 1 && has(out, "--env takes NAME"));
    CHECK(run_cli(kKill + L"--env=" + var + L"=other", out) == 0 && ended(c));
    CHECK(running(a) && running(b));
    CHECK(run_cli(kKill + L"--trace " + by_value + L" --all", out) == 0 && ended(a) && ended(b) && !has(out, secret));
    if (x86_pid != 0) {
        CHECK(WaitForSingleObject(x86.info.hProcess, kExitTimeoutMs) == WAIT_OBJECT_0);
    }
    CHECK(SetEnvironmentVariableW(var.c_str(), nullptr));
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc >= 3 && std::wcscmp(argv[1], L"--child") == 0) {
        return child_main(argv[2], argc >= 4 && std::wcscmp(argv[3], L"listen") == 0);
    }
    if (argc >= 3 && std::wcscmp(argv[1], L"--agent") == 0) {
        return agent_main(argc, argv);
    }
    if (argc < 4) {
        std::fprintf(stderr, "usage: wk_match_test.exe <windows-kill.exe> <scratch dir> <wk_gui_child.exe> "
                             "[32-bit wk_tree_node.exe]\n");
        return 2;
    }
    g_cli = argv[1];
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    g_self = self;
    const std::wstring tag = std::to_wstring(GetCurrentProcessId()) + L"x" + std::to_wstring(GetTickCount64() % 100000);
    g_dir = std::wstring(argv[2]) + L"\\match-" + tag;
    CreateDirectoryW(g_dir.c_str(), nullptr);
    Job job; /* every target ends with it, whatever happens */
    g_job = &job;
    test_searches(tag);
    test_exit_wait(tag);
    test_one_wait(tag, argv[3]);
    test_escalate(tag);
    test_git_bash(tag);
    test_environment(tag, argc >= 5 ? argv[4] : nullptr);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all match checks passed\n");
    return 0;
}
