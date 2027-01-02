/*
 * Process tree test: wk_open_descendants and the CLI's --tree and --descendants-only. Windows only.
 *
 * Each case starts a tree of wk_tree_node.exe (root -> child -> grandchild, on one new console):
 *
 *   - wk_open_descendants: the count query, a capacity too small, and the handles, grandchild first;
 *     wk_open_descendants_handle finds the same; wk_close_handles clears the array.
 *   - --tree --wait: all three get exactly one Ctrl+C and exit; the CLI exits 0.
 *   - --descendants-only --wait: the child and grandchild get one each, the root none; the CLI exits 0.
 *   - --descendants-only on a process without children: exit 3 (0 with --ok-if-missing), nothing sent.
 *   - -0 --wait with --tree and --descendants-only: exit 8 while they run, 0 once every process listed at the start
 *     has exited, and no node gets a signal.
 *   - --tree on `cmd /c wrap.cmd`, whose batch file runs a node and then a line more: the node gets
 *     Ctrl+C, cmd.exe is skipped (sent Ctrl+C, it would ask "Terminate batch job (Y/N)?" and hang),
 *     and the batch file goes on to its last line and ends.
 *   - The same with a node that exits with STATUS_CONTROL_C_EXIT, as a program ended by Ctrl+C does: cmd.exe
 *     waits at "Terminate batch job (Y/N)?" and is left there; with --end-batch-prompt it is ended, with --wait
 *     and (watched for 5 s) without.
 *   - A node that ignores Ctrl+C, ended by --force-after with --ctrl-c-exit-code: its cmd.exe asks the same, and
 *     --end-batch-prompt ends it (the force counts as this call's doing, though the Ctrl+C was ignored).
 *   - Two batch files side by side, started by a third: `cmd /c outer.cmd` runs `start /b cmd /c a.cmd` and then
 *     `cmd /c b.cmd`. Node a exits 0, so a.cmd goes on; node b exits with STATUS_CONTROL_C_EXIT, so b.cmd asks.
 *     --end-batch-prompt --wait ends b's cmd.exe and then outer's (which asks once b's cmd.exe exits), and leaves
 *     a's alone: one shell's watch never holds up or ends a sibling's.
 *   - -SIGKILL --tree on a root that starts processes one after the other while it is being ended: every one is ended
 *     too, and in the --json output; with more than the library ends in one call, the rest is reported, exit 7. Also
 *     when the root has exited by itself before its turn.
 *   - -SIGINT --tree --force-after on a root that starts two processes at its Ctrl+C: ended too, each with its line.
 *   - --escalate: a tree that exits on the first step; one process that ignores Ctrl+C and exits on Ctrl+Break; one
 * that survives both and is ended by KILL; a batch file whose cmd.exe is left at "Terminate batch job (Y/N)?" by the
 *     first step, and is ended by KILL.
 *   - wk_escalate where the send to a batch file's node fails and one to another node goes through: its wait is over
 *     once that one has exited, though the skipped cmd.exe runs on.
 *   - With a 32-bit wk_tree_node.exe (optional): --tree on a 32-bit root and child from this tool, and
 *     -SIGSHUTDOWN to a 32-bit node, whose handler must get CTRL_SHUTDOWN_EVENT (the helper's event 4).
 *
 * Usage: wk_cli_tree_test.exe <windows-kill.exe> <wk_tree_node.exe> <scratch dir> [32-bit wk_tree_node.exe]
 */
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include "test_support.hpp"
#include "windows_kill.hpp"

using namespace wk_test;

namespace {

std::wstring g_dir;
std::wstring g_node_exe;

/* Runs the CLI with `args` on a console of its own and returns its exit code (-1 on a timeout). */
long run_cli(const std::wstring& exe, const std::wstring& args) {
    Child cli;
    if (!launch(exe, args, CREATE_NEW_CONSOLE, cli)) {
        std::fprintf(stderr, "could not start %ls\n", exe.c_str());
        return -2;
    }
    const long code = wait_for_exit(cli, 30000);
    if (code == -1) {
        TerminateProcess(cli.info.hProcess, 1);
    }
    release(cli);
    return code;
}

/* A file's text, or "" when it can't be read. */
std::string read_text(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::string text;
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

/* How many signals that node got. */
int signals_of(const std::wstring& name) {
    return lines_in(g_dir + L"\\" + name + L".signals");
}

/* A started tree: the PIDs of its nodes, root first, and a handle on each. */
struct Tree {
    std::wstring names[3];
    DWORD pids[3] = {0, 0, 0};
    HANDLE handles[3] = {nullptr, nullptr, nullptr};
    int size = 0;
};

void end_tree(Tree& tree) {
    for (int i = 0; i < tree.size; ++i) {
        if (tree.handles[i] != nullptr) {
            TerminateProcess(tree.handles[i], 1);
            CloseHandle(tree.handles[i]);
            tree.handles[i] = nullptr;
        }
    }
}

/* Starts a tree of depth `depth` named `name` and waits until every node is ready. */
bool start_tree(const std::wstring& name, int depth, Tree& tree, const std::wstring& node_exe = g_node_exe) {
    tree.size = depth + 1;
    std::wstring node = name;
    for (int i = 0; i < tree.size; ++i, node += L'c') {
        tree.names[i] = node;
        DeleteFileW((g_dir + L"\\" + node + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + node + L".signals").c_str());
    }
    Child root;
    if (!launch(node_exe, L"\"" + g_dir + L"\" " + name + L" " + std::to_wstring(depth), CREATE_NEW_CONSOLE, root)) {
        std::fprintf(stderr, "could not start the tree %ls\n", name.c_str());
        return false;
    }
    release(root);
    for (int i = 0; i < tree.size; ++i) {
        if (!read_pid(g_dir + L"\\" + tree.names[i] + L".ready", kReadyTimeoutMs, tree.pids[i])) {
            std::fprintf(stderr, "node %ls did not start\n", tree.names[i].c_str());
            end_tree(tree);
            return false;
        }
        tree.handles[i] =
            OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, tree.pids[i]);
    }
    return true;
}

bool exited(const Tree& tree, int i) {
    return tree.handles[i] != nullptr && WaitForSingleObject(tree.handles[i], 5000) == WAIT_OBJECT_0;
}

void library_case() {
    Tree tree;
    if (!start_tree(L"lib", 2, tree)) {
        ++failures;
        return;
    }
    uint32_t count = 99;
    uint32_t unopened = 99;
    CHECK(wk_open_descendants(tree.pids[0], nullptr, 0, &count, &unopened) == WK_OK);
    std::printf("library: count query %u, unopened %u\n", count, unopened);
    CHECK(count == 2);
    CHECK(unopened == 0);

    void* handles[4] = {nullptr, nullptr, nullptr, nullptr};
    CHECK(wk_open_descendants(tree.pids[0], handles, 1, &count, nullptr) == WK_ERR_BUFFER_TOO_SMALL);
    CHECK(count == 2);
    CHECK(handles[0] == nullptr);

    CHECK(wk_open_descendants(tree.pids[0], handles, 4, &count, &unopened) == WK_OK);
    CHECK(count == 2);
    if (count == 2) {
        const DWORD first = GetProcessId(static_cast<HANDLE>(handles[0]));
        const DWORD second = GetProcessId(static_cast<HANDLE>(handles[1]));
        std::printf("library: order %lu, %lu (grandchild %lu, child %lu)\n", first, second, tree.pids[2], tree.pids[1]);
        CHECK(first == tree.pids[2]);
        CHECK(second == tree.pids[1]);
    }
    wk_close_handles(handles, count);
    CHECK(handles[0] == nullptr && handles[1] == nullptr);

    CHECK(wk_open_descendants_handle(tree.handles[0], handles, 4, &count, &unopened) == WK_OK);
    CHECK(count == 2 && GetProcessId(static_cast<HANDLE>(handles[0])) == tree.pids[2]);
    wk_close_handles(handles, count);

    /* The C++ wrapper: the same two, grandchild first, owned and closed by wk::descendants. */
    {
        wk::descendants found = wk::open_descendants(tree.pids[0]);
        CHECK(found.size() == 2 && found.unopened() == 0);
        if (found.size() == 2) {
            CHECK(GetProcessId(static_cast<HANDLE>(found[0])) == tree.pids[2]);
            CHECK(GetProcessId(static_cast<HANDLE>(found[1])) == tree.pids[1]);
        }
        wk::descendants by_handle = wk::open_descendants_handle(tree.handles[0]);
        CHECK(by_handle.size() == 2);
        found = std::move(by_handle);                  /* closes the first list's handles */
        CHECK(found.size() == 2 && by_handle.empty()); // NOLINT(bugprone-use-after-move): moved-from is empty
        bool threw = false;
        try {
            (void)wk::open_descendants(0x7FFFFFF0u); /* no such process */
        } catch (const wk::error& e) {
            threw = e.status() == wk::status::no_such_process;
        }
        CHECK(threw);
    }

    /* The grandchild has no children. */
    CHECK(wk_open_descendants(tree.pids[2], handles, 4, &count, &unopened) == WK_OK);
    CHECK(count == 0);
    end_tree(tree);
}

/* -0 --wait with a tree: it waits for the processes there at the start, and sends nothing. */
void exit_wait_case(const std::wstring& cli) {
    Tree tree;
    if (!start_tree(L"exits", 2, tree)) {
        ++failures;
        return;
    }
    const std::wstring root = std::to_wstring(tree.pids[0]);
    CHECK(run_cli(cli, L"-0 --tree --wait=300 " + root) == 8);
    const std::wstring file = g_dir + L"\\exits.json";
    CHECK(run_cli_to_file(cli, L"-0 --tree --json --wait=0 " + root, file) == 8);
    std::string text = read_text(file);
    CHECK(text.find("{\"ok\":false,\"list_status\":\"ok\",\"pid\":" + std::to_string(tree.pids[0]) +
                    ",\"signal\":\"0\",") == 0);
    std::size_t at = 0;
    for (const int i : {2, 1, 0}) { /* deepest first, as a send */
        at = text.find("\"pid\":" + std::to_string(tree.pids[i]) + ",\"signal\":\"0\",\"method\"", at);
        CHECK(at != std::string::npos);
    }
    CHECK(text.find("\"exited\":true") == std::string::npos);

    /* The two below the root exit during the wait: that is all of --descendants-only's, not all of --tree's. */
    const auto end_later = [&tree](int first, int last) {
        return std::thread([&tree, first, last] {
            Sleep(3000);
            for (int i = first; i <= last; ++i) {
                TerminateProcess(tree.handles[i], 0);
            }
        });
    };
    std::thread ends = end_later(1, 2);
    CHECK(run_cli(cli, L"-0 --descendants-only --wait=25s " + root) == 0);
    ends.join();
    CHECK(WaitForSingleObject(tree.handles[0], 0) == WAIT_TIMEOUT);
    CHECK(run_cli(cli, L"-0 --descendants-only --wait=25s " + root) == 3); /* none is left */
    CHECK(run_cli(cli, L"-0 --tree --wait=300 " + root) == 8);
    ends = end_later(0, 0);
    CHECK(run_cli(cli, L"-0 --tree --wait=25s " + root) == 0);
    ends.join();
    for (const std::wstring& name : tree.names) {
        CHECK(signals_of(name) == 0);
    }
    end_tree(tree);
}

void tree_case(const std::wstring& cli) {
    Tree tree;
    if (!start_tree(L"tree", 2, tree)) {
        ++failures;
        return;
    }
    const long code = run_cli(cli, L"-SIGINT --tree " + std::to_wstring(tree.pids[0]) + L" --wait=10000");
    std::printf("--tree exit=%ld signals root=%d child=%d grandchild=%d\n", code, signals_of(tree.names[0]),
                signals_of(tree.names[1]), signals_of(tree.names[2]));
    CHECK(code == 0);
    for (int i = 0; i < 3; ++i) {
        CHECK(signals_of(tree.names[i]) == 1);
        CHECK(exited(tree, i));
    }
    end_tree(tree);
}

void children_case(const std::wstring& cli) {
    Tree tree;
    if (!start_tree(L"kids", 2, tree)) {
        ++failures;
        return;
    }
    const long code = run_cli(cli, L"-SIGINT --descendants-only " + std::to_wstring(tree.pids[0]) + L" --wait=10000");
    std::printf("--descendants-only exit=%ld signals root=%d child=%d grandchild=%d\n", code, signals_of(tree.names[0]),
                signals_of(tree.names[1]), signals_of(tree.names[2]));
    CHECK(code == 0);
    CHECK(signals_of(tree.names[0]) == 0);
    CHECK(signals_of(tree.names[1]) == 1);
    CHECK(signals_of(tree.names[2]) == 1);
    CHECK(alive_after(tree.handles[0], 0));
    end_tree(tree);
}

void leaf_case(const std::wstring& cli) {
    Tree tree;
    if (!start_tree(L"leaf", 0, tree)) {
        ++failures;
        return;
    }
    const long code = run_cli(cli, L"-SIGINT --descendants-only " + std::to_wstring(tree.pids[0]));
    std::printf("--descendants-only on a leaf exit=%ld signals=%d\n", code, signals_of(tree.names[0]));
    CHECK(code == 3);
    CHECK(run_cli(cli, L"-SIGINT --descendants-only --ok-if-missing " + std::to_wstring(tree.pids[0])) == 0);
    CHECK(signals_of(tree.names[0]) == 0);
    CHECK(alive_after(tree.handles[0], 0));
    end_tree(tree);
}

/* One root node, started with `mode` after its depth (0). */
bool start_node_with(const wchar_t* name, const wchar_t* mode, Child& node) {
    DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
    DeleteFileW((g_dir + L"\\" + name + L".signals").c_str());
    DWORD pid = 0;
    if (!launch(g_node_exe, L"\"" + g_dir + L"\" " + name + L" 0" + mode, CREATE_NEW_CONSOLE, node)) {
        return false;
    }
    if (!read_pid(g_dir + L"\\" + name + L".ready", kReadyTimeoutMs, pid)) {
        TerminateProcess(node.info.hProcess, 1);
        release(node);
        return false;
    }
    return true;
}

void escalate_case(const std::wstring& cli) {
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring json = g_dir + L"\\escalate.json";
    std::string out;
    const auto run = [&](const std::wstring& args) { /* with its --json output, through cmd /c */
                                                     DeleteFileW(json.c_str());
                                                     const long code = run_cli(std::wstring(system) + L"\\cmd.exe",
                                                                               L"/c \"\"" + cli + L"\" --json " + args +
                                                                                   L" > \"" + json + L"\"\"");
                                                     out = read_text(json);
                                                     std::printf("%ls exit=%ld\n  %s\n", args.c_str(), code,
                                                                 out.c_str());
                                                     return code;
    };
    const auto has = [&out](const char* part) {
        return out.find(part) != std::string::npos;
    };

    /* A tree that exits on the first step: no later one is sent. */
    Tree tree;
    if (start_tree(L"esc", 2, tree)) {
        CHECK(run(L"--escalate=INT:15s,BREAK:15s,KILL --allow-terminate --tree " + std::to_wstring(tree.pids[0])) == 0);
        CHECK(has("\"ended_by\":\"SIGINT\"") && !has("SIGBREAK") && !has("SIGKILL") && !has("\"ended_by\":null"));
        for (int i = 0; i < 3; ++i) {
            CHECK(signals_of(tree.names[i]) == 1 && exited(tree, i));
        }
        end_tree(tree);
    } else {
        ++failures;
    }

    /* One that ignores Ctrl+C: the next step's Ctrl+Break, the first signal it sees, ends it. */
    Child node;
    if (start_node_with(L"escbreak", L" ignore-ctrl-c", node)) {
        CHECK(run(L"--escalate=INT:500ms,BREAK:15s,KILL --allow-terminate " + std::to_wstring(node.info.dwProcessId)) ==
              0);
        CHECK(has("\"ended_by\":\"SIGBREAK\"") && has("\"ctrl_c_ignored\":true") && !has("SIGKILL"));
        CHECK(signals_of(L"escbreak") == 1 && wait_for_exit(node, 5000) == 0);
        TerminateProcess(node.info.hProcess, 1);
        release(node);
    } else {
        ++failures;
    }

    /* One that stays after both (late-on-exit starts nothing, with 0): without KILL it is still running (8), and KILL
     * ends it. */
    if (start_node_with(L"escstay", L" late-on-exit=0", node)) {
        const std::wstring pid = std::to_wstring(node.info.dwProcessId);
        CHECK(run(L"--escalate=INT:300,BREAK:300 " + pid) == 8);
        CHECK(has("\"ended_by\":null") && has("\"exited\":false"));
        CHECK(signals_of(L"escstay") == 2 && alive_after(node.info.hProcess, 0));
        CHECK(run(L"--escalate=INT:300,BREAK:300,KILL --allow-terminate " + pid) == 0);
        CHECK(has("\"ended_by\":\"SIGKILL\"") && has("\"forced\":true"));
        CHECK(signals_of(L"escstay") == 4 && wait_for_exit(node, 5000) == 1);
        TerminateProcess(node.info.hProcess, 1);
        release(node);
    } else {
        ++failures;
    }
}

/* How batch_case's node exits, and how the CLI is run. */
enum class Batch { Exits0, CtrlCExitLeft, CtrlCExitEndWait, CtrlCExitEndNoWait, IgnoresForced, Escalated };

/* cmd /c wrap.cmd: a batch file that runs a node, then writes batch.after. */
void batch_case(const std::wstring& cli, Batch mode) {
    const bool ctrl_c_exit = mode != Batch::Exits0;
    const wchar_t* node_mode = mode == Batch::IgnoresForced ? L" ignore-ctrl-c" : ctrl_c_exit ? L" ctrl-c-exit" : L"";
    const std::wstring script = g_dir + L"\\wrap.cmd";
    const std::wstring after = g_dir + L"\\batch.after";
    DeleteFileW(after.c_str());
    DeleteFileW((g_dir + L"\\batch.ready").c_str());
    DeleteFileW((g_dir + L"\\batch.signals").c_str());
    HANDLE file = CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "could not write %ls\n", script.c_str());
        ++failures;
        return;
    }
    const std::wstring wide = L"@echo off\r\n\"" + g_node_exe + L"\" \"" + g_dir + L"\" batch 0" + node_mode +
                              L"\r\necho done> \"" + after + L"\"\r\n";
    std::string text; /* the paths are ASCII */
    for (const wchar_t c : wide) {
        text.push_back(static_cast<char>(c));
    }
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);

    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    Child cmd;
    if (!launch(std::wstring(system) + L"\\cmd.exe", L"/c \"" + script + L"\"", CREATE_NEW_CONSOLE, cmd)) {
        std::fprintf(stderr, "could not start cmd.exe\n");
        ++failures;
        return;
    }
    DWORD node_pid = 0;
    if (!read_pid(g_dir + L"\\batch.ready", kReadyTimeoutMs, node_pid)) {
        std::fprintf(stderr, "the batch file's node did not start\n");
        TerminateProcess(cmd.info.hProcess, 1);
        release(cmd);
        ++failures;
        return;
    }
    Sleep(kSettleMs);
    const wchar_t* extra = mode == Batch::IgnoresForced
                               ? L" --end-batch-prompt --force-after=1000 --ctrl-c-exit-code --json"
                           : mode == Batch::CtrlCExitEndWait   ? L" --end-batch-prompt --wait=10000"
                           : mode == Batch::CtrlCExitEndNoWait ? L" --end-batch-prompt"
                           : mode == Batch::Escalated          ? L""
                           : mode == Batch::CtrlCExitLeft      ? L"" /* a wait would report it still running */
                                                               : L" --wait=10000";
    const std::wstring sends =
        mode == Batch::Escalated ? L"--escalate=INT:3s,BREAK:2s,KILL --allow-terminate" : L"-SIGINT";
    const std::wstring args = sends + L" --tree " + std::to_wstring(cmd.info.dwProcessId) + extra;
    const std::wstring json = g_dir + L"\\batch.json";
    DeleteFileW(json.c_str());
    /* IgnoresForced: --json through cmd /c, to check the node was reported as ignoring Ctrl+C (the forced path). */
    const ULONGLONG began = GetTickCount64();
    const long code =
        mode == Batch::IgnoresForced
            ? run_cli(std::wstring(system) + L"\\cmd.exe", L"/c \"\"" + cli + L"\" " + args + L" > \"" + json + L"\"\"")
            : run_cli(cli, args);
    const ULONGLONG took = GetTickCount64() - began;
    const long cmd_exit = wait_for_exit(cmd, 5000);
    const bool went_on = GetFileAttributesW(after.c_str()) != INVALID_FILE_ATTRIBUTES;
    std::printf("--tree on cmd /c wrap.cmd (%ls%ls) exit=%ld node signals=%d cmd exit=0x%lX batch went on=%s\n",
                mode == Batch::IgnoresForced ? L"node ignores Ctrl+C"
                : ctrl_c_exit                ? L"node exits 0xC000013A"
                                             : L"node exits 0",
                extra, code, signals_of(L"batch"), static_cast<unsigned long>(cmd_exit), went_on ? "yes" : "no");
    CHECK(code == 0);
    CHECK(signals_of(L"batch") == (mode == Batch::IgnoresForced ? 0 : 1));
    switch (mode) {
        case Batch::Exits0: /* left alone, it goes on when its child exits */
            CHECK(cmd_exit == 0 && went_on);
            break;
        case Batch::CtrlCExitEndWait:
        case Batch::CtrlCExitEndNoWait: /* at the prompt: ended, as a Ctrl+C would have */
            CHECK(cmd_exit == static_cast<long>(STATUS_CONTROL_C_EXIT) && !went_on);
            break;
        case Batch::Escalated: /* skipped by the first two steps, ended by the third */
            CHECK(cmd_exit == 1 && !went_on);
            CHECK(took >= 4900); /* the second step sends nothing, and still gives the cmd.exe its time */
            break;
        case Batch::IgnoresForced: {
            CHECK(cmd_exit == static_cast<long>(STATUS_CONTROL_C_EXIT) && !went_on);
            const std::string out = read_text(json);
            const std::string key = "\"pid\":" + std::to_string(node_pid) + ",";
            const std::size_t at = out.find(key);
            const std::size_t end = out.find('}', at);
            std::printf("  json: %s\n", out.c_str());
            CHECK(at != std::string::npos &&
                  out.substr(at, end - at).find("\"ctrl_c_ignored\":true") != std::string::npos);
            break;
        }
        case Batch::CtrlCExitLeft: /* still at the prompt */
            CHECK(cmd_exit == -1 && !went_on);
            break;
    }
    if (cmd_exit == -1) {
        TerminateProcess(cmd.info.hProcess, 1);
    }
    release(cmd);
}

/* A 32-bit root and child, signaled by this tool (through wk-helper-x86.exe from a 64-bit one). */
void x86_case(const std::wstring& cli, const std::wstring& node_x86) {
    Tree tree;
    if (!start_tree(L"wow", 1, tree, node_x86)) {
        ++failures;
        return;
    }
    const long code = run_cli(cli, L"-SIGINT --tree " + std::to_wstring(tree.pids[0]) + L" --wait=10000");
    std::printf("--tree on a 32-bit tree exit=%ld signals root=%d child=%d\n", code, signals_of(tree.names[0]),
                signals_of(tree.names[1]));
    CHECK(code == 0);
    for (int i = 0; i < 2; ++i) {
        CHECK(signals_of(tree.names[i]) == 1);
        CHECK(exited(tree, i));
    }
    end_tree(tree);

    Tree shut;
    if (!start_tree(L"wowshut", 0, shut, node_x86)) {
        ++failures;
        return;
    }
    const long shut_code = run_cli(cli, L"-SIGSHUTDOWN " + std::to_wstring(shut.pids[0]) + L" --wait=10000");
    /* The node writes "shutdown" for CTRL_SHUTDOWN_EVENT only. */
    char logged[16] = {0};
    const HANDLE file = CreateFileW((g_dir + L"\\" + shut.names[0] + L".signals").c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD read = 0;
        ReadFile(file, logged, sizeof(logged) - 1, &read, nullptr);
        CloseHandle(file);
    }
    std::printf("-SIGSHUTDOWN to a 32-bit node exit=%ld logged=%s", shut_code, logged[0] != 0 ? logged : "nothing\n");
    CHECK(shut_code == 0);
    CHECK(std::strcmp(logged, "shutdown\n") == 0);
    CHECK(exited(shut, 0));
    end_tree(shut);
}

/* Writes ASCII text (the paths are) to a file. */
bool write_ascii(const std::wstring& path, const std::wstring& wide) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::string text;
    for (const wchar_t c : wide) {
        text.push_back(static_cast<char>(c));
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != 0;
    CloseHandle(file);
    return ok && written == text.size();
}

/*
 * wk_escalate on two overlapping trees, without their roots: `cmd /c` above a batch file's cmd.exe above a node that
 * ends by Ctrl+C. The second tree doesn't list the batch file's cmd.exe, but the first one's link from it to the node
 * must stay: without it, WK_TREE_END_BATCH_PROMPT doesn't see that it is at its question.
 */
void overlapping_trees_case() {
    DeleteFileW((g_dir + L"\\over.ready").c_str());
    DeleteFileW((g_dir + L"\\over.after").c_str());
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring shell = std::wstring(system) + L"\\cmd.exe";
    const std::wstring script = g_dir + L"\\over.cmd";
    Child outer;
    if (!write_ascii(script, L"@echo off\r\n\"" + g_node_exe + L"\" \"" + g_dir +
                                 L"\" over 0 ctrl-c-exit\r\necho done> \"" + g_dir + L"\\over.after\"\r\n") ||
        !launch(shell, L"/c \"\"" + shell + L"\" /c \"" + script + L"\"\"", CREATE_NEW_CONSOLE, outer)) {
        std::fprintf(stderr, "could not write over.cmd or start cmd.exe\n");
        ++failures;
        return;
    }
    DWORD node_pid = 0;
    void* node = nullptr;
    void* roots[2] = {outer.info.hProcess, nullptr};
    wk_process_details details{};
    const bool found = read_pid(g_dir + L"\\over.ready", kReadyTimeoutMs, node_pid) &&
                       wk_open_process(node_pid, &node, nullptr) == WK_OK &&
                       wk_get_process_details(node, &details, nullptr, 0) == WK_OK && details.parent_pid != 0 &&
                       wk_open_process(details.parent_pid, &roots[1], nullptr) == WK_OK;
    CHECK(found && details.parent_pid != outer.info.dwProcessId);
    if (found) {
        Sleep(kSettleMs);
        const wk_step step{WK_SIGINT, 10000};
        wk_process_result* rows = nullptr;
        wk_tree_result t{};
        t.struct_size = sizeof(t);
        CHECK(wk_escalate(roots, 2, &step, 1, nullptr, WK_FOR_TREE, WK_TREE_DESCENDANTS_ONLY | WK_TREE_END_BATCH_PROMPT,
                          nullptr, &rows, &t) == WK_OK);
        std::printf("overlapping trees: count=%u ok=%d\n", t.count, t.ok);
        CHECK(t.count == 2 && t.ok == 1); /* the batch file's cmd.exe and the node, once each */
        wk_free_results(rows);
        CHECK(wait_for_exit(outer, 5000) != -1);
        CHECK(GetFileAttributesW((g_dir + L"\\over.after").c_str()) == INVALID_FILE_ATTRIBUTES);
    }
    for (void* process : {node, roots[1], roots[0]}) { /* this test's own; most have exited */
        if (process != nullptr) {
            const HANDLE end = OpenProcess(PROCESS_TERMINATE, FALSE, GetProcessId(process));
            if (end != nullptr) {
                TerminateProcess(end, 1);
                CloseHandle(end);
            }
        }
    }
    wk_close_handles(&node, 1);
    wk_close_handles(&roots[1], 1);
    release(outer);
}

/*
 * wk_escalate with the helper alone, which refuses a console that others are on: the Ctrl+C to a batch file's node
 * fails, and one to a node with a console of its own goes through. The step is over once that node has exited: the
 * skipped cmd.exe, which waits for the other, can't hold it to its full time.
 */
void stuck_shell_case() {
    DeleteFileW((g_dir + L"\\stuck.ready").c_str());
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring script = g_dir + L"\\stuck.cmd";
    Child shell;
    if (!write_ascii(script, L"@echo off\r\n\"" + g_node_exe + L"\" \"" + g_dir + L"\" stuck 0\r\n") ||
        !launch(std::wstring(system) + L"\\cmd.exe", L"/c \"" + script + L"\"", CREATE_NEW_CONSOLE, shell)) {
        std::fprintf(stderr, "could not write stuck.cmd or start cmd.exe\n");
        ++failures;
        return;
    }
    DWORD node_pid = 0;
    void* node = nullptr;
    Child alone;
    const bool ready = read_pid(g_dir + L"\\stuck.ready", kReadyTimeoutMs, node_pid) &&
                       wk_open_process(node_pid, &node, nullptr) == WK_OK && start_node_with(L"alone", L"", alone);
    CHECK(ready);
    if (ready) {
        Sleep(kSettleMs);
        void* const roots[2] = {shell.info.hProcess, alone.info.hProcess};
        const wk_step step{WK_SIGINT, 20000};
        const wk_options opts{sizeof(wk_options), WK_METHOD_HELPER_ATTACH, 0, 0};
        wk_process_result* rows = nullptr;
        wk_tree_result t{};
        t.struct_size = sizeof(t);
        t.entry_size = sizeof(wk_process_result);
        const ULONGLONG began = GetTickCount64();
        CHECK(wk_escalate(roots, 2, &step, 1, &opts, WK_FOR_TREE, WK_TREE_END_BATCH_PROMPT, nullptr, &rows, &t) ==
              WK_OK);
        const ULONGLONG waited = GetTickCount64() - began;
        std::printf("a skipped cmd.exe over a failed send: count=%u ok=%d in %llu ms\n", t.count, t.ok, waited);
        CHECK(waited < 15000);
        CHECK(t.count == 3 && t.ok == 0);
        if (t.count == 3) { /* the batch file's node, its cmd.exe, the node alone */
            CHECK(!wk_succeeded(rows[0].status) && rows[0].exited == 0);
            CHECK(rows[1].skipped == 1 && rows[1].exited == 0 && rows[1].forced == 0);
            CHECK(wk_succeeded(rows[2].status) && rows[2].exited == 1);
        }
        wk_free_results(rows);
    }
    if (node != nullptr) { /* this test's own, as the two below */
        if (const HANDLE end = OpenProcess(PROCESS_TERMINATE, FALSE, node_pid)) {
            TerminateProcess(end, 1);
            CloseHandle(end);
        }
        wk_close_handles(&node, 1);
    }
    for (Child* child : {&shell, &alone}) {
        if (child->started) {
            TerminateProcess(child->info.hProcess, 1);
            release(*child);
        }
    }
}

/* outer.cmd starts a.cmd in the background and runs b.cmd: two batch shells side by side, under a third. */
void side_by_side_case(const std::wstring& cli) {
    const std::wstring names[] = {L"a", L"b", L"outer"};
    for (const std::wstring& name : names) {
        DeleteFileW((g_dir + L"\\" + name + L".after").c_str());
        DeleteFileW((g_dir + L"\\side" + name + L".ready").c_str());
        DeleteFileW((g_dir + L"\\side" + name + L".signals").c_str());
    }
    const auto batch = [](const std::wstring& name, const wchar_t* mode) {
        return L"@echo off\r\n\"" + g_node_exe + L"\" \"" + g_dir + L"\" side" + name + L" 0" + mode +
               L"\r\necho done> \"" + g_dir + L"\\" + name + L".after\"\r\n";
    };
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring shell = std::wstring(system) + L"\\cmd.exe";
    const bool written =
        write_ascii(g_dir + L"\\a.cmd", batch(L"a", L"")) &&
        write_ascii(g_dir + L"\\b.cmd", batch(L"b", L" ctrl-c-exit")) &&
        write_ascii(g_dir + L"\\outer.cmd", L"@echo off\r\nstart \"\" /b \"" + shell + L"\" /c \"" + g_dir +
                                                L"\\a.cmd\"\r\n\"" + shell + L"\" /c \"" + g_dir +
                                                L"\\b.cmd\"\r\necho done> \"" + g_dir + L"\\outer.after\"\r\n");
    Child outer;
    if (!written || !launch(shell, L"/c \"" + g_dir + L"\\outer.cmd\"", CREATE_NEW_CONSOLE, outer)) {
        std::fprintf(stderr, "could not write the batch files or start cmd.exe\n");
        ++failures;
        return;
    }
    DWORD pid = 0;
    if (!read_pid(g_dir + L"\\sidea.ready", kReadyTimeoutMs, pid) ||
        !read_pid(g_dir + L"\\sideb.ready", kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "the side-by-side batch files' nodes did not start\n");
        TerminateProcess(outer.info.hProcess, 1);
        release(outer);
        ++failures;
        return;
    }
    Sleep(kSettleMs);
    const long code = run_cli(cli, L"-SIGINT --tree " + std::to_wstring(outer.info.dwProcessId) +
                                       L" --end-batch-prompt --wait=10000");
    const long outer_exit = wait_for_exit(outer, 5000);
    const auto went_on = [](const wchar_t* name) {
        return GetFileAttributesW((g_dir + L"\\" + name + L".after").c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    std::printf("--tree on two batch files side by side exit=%ld signals a=%d b=%d outer exit=0x%lX went on a=%s "
                "b=%s outer=%s\n",
                code, signals_of(L"sidea"), signals_of(L"sideb"), static_cast<unsigned long>(outer_exit),
                went_on(L"a") ? "yes" : "no", went_on(L"b") ? "yes" : "no", went_on(L"outer") ? "yes" : "no");
    CHECK(code == 0);
    CHECK(signals_of(L"sidea") == 1 && signals_of(L"sideb") == 1);
    CHECK(went_on(L"a") && !went_on(L"b") && !went_on(L"outer"));
    CHECK(outer_exit == static_cast<long>(STATUS_CONTROL_C_EXIT));
    if (outer_exit == -1) {
        TerminateProcess(outer.info.hProcess, 1);
    }
    release(outer);
}

} // namespace

/*
 * wk_send_tree with force_after_ms, as --tree --force-after calls it, counts from the last send: a 40-process chain
 * whose nodes stay 1.5 s after their signal, forced at 500 ms. The last one sent to gets its 500 ms too. Timed by the
 * trace, which this process gets as the library sends: when a node's handler runs, or a line is read from the CLI,
 * depends on the machine's load. Each send is held up a little, so a clock started before them would be seen.
 */
void force_after_last_send_case() {
    constexpr int kDepth = 39;
    const std::wstring leaf = g_dir + L"\\late" + std::wstring(kDepth, L'c') + L".ready";
    DeleteFileW(leaf.c_str());
    Child root;
    DWORD pid = 0;
    if (!launch(g_node_exe, L"\"" + g_dir + L"\" late " + std::to_wstring(kDepth), CREATE_NEW_CONSOLE, root) ||
        !read_pid(leaf, 60000, pid)) {
        std::fprintf(stderr, "the late tree did not start\n");
        ++failures;
        if (root.info.hProcess != nullptr) {
            TerminateProcess(root.info.hProcess, 1);
            release(root);
        }
        return;
    }
    int sent = 0;
    ULONGLONG last_send = 0;
    ULONGLONG first_force = 0;
    wk::set_trace([&](const wk::trace_event& e) {
        if (e.signal == wk::signal::sigint && e.outcome == wk::trace_outcome::delivered) {
            ++sent;
            last_send = GetTickCount64();
            Sleep(10);
        } else if (e.signal == wk::signal::sigkill && first_force == 0) {
            first_force = GetTickCount64();
        }
    });
    const wk_options traced{sizeof(wk_options), WK_METHOD_DEFAULT, WK_FLAG_DEBUG_TRACE, 0};
    const wk_wait_options forcing{sizeof(wk_wait_options), WK_NO_WAIT, 500, 0};
    wk_process_result* rows = nullptr;
    wk_tree_result t{};
    const ULONGLONG began = GetTickCount64();
    const wk_status status = wk_send_tree(root.info.dwProcessId, WK_SIGINT, &traced, &forcing, nullptr, &rows, &t);
    const ULONGLONG ended = GetTickCount64();
    wk::set_trace(nullptr);
    wk_free_results(rows);
    const bool forced = first_force != 0; /* none if this process was held up until they had all exited */
    std::printf("tree, force_after_ms=500: status=%d ok=%d sent=%d in %llu ms, %s %lld ms after the last\n", status,
                t.ok, sent, last_send - began, forced ? "forced" : "all exited",
                static_cast<long long>((forced ? first_force : ended) - last_send));
    CHECK(status == WK_OK && t.ok == 1 && t.count == kDepth + 1);
    CHECK(sent == kDepth + 1);
    CHECK((forced ? first_force : ended) >= last_send + 450); /* the tick counts in steps of up to 16 ms */
    CHECK(WaitForSingleObject(root.info.hProcess, 5000) == WAIT_OBJECT_0);
    TerminateProcess(root.info.hProcess, 1);
    release(root);
}

/*
 * -SIGKILL --tree while the tree goes on starting processes. The root starts `burst` nodes, one right after the
 * other, once its child has exited, and the child is the first to be ended. The CLI is held right then: with --trace
 * it writes a line after each end, here to a pipe that is already full. Once the node number `until` runs, the pipe
 * is closed and the CLI goes on, ending the root in the middle of its burst. So the late nodes are always started
 * after the listing, whatever the machine's speed. With root_exits, the root starts them all and exits first.
 * Before 4.0.0-beta.22 they all went on running, with exit code 0.
 */
void late_children_case(const std::wstring& cli, int burst, int until, bool all_ended, bool root_exits = false) {
    const int failed_before = failures;
    DeleteFileW((g_dir + L"\\burst.ready").c_str());
    DeleteFileW((g_dir + L"\\burstc.ready").c_str());
    for (int i = 0; i < burst; ++i) {
        DeleteFileW((g_dir + L"\\burstl" + std::to_wstring(i) + L".ready").c_str());
    }
    const Job job;
    Child root;
    DWORD pid = 0;
    DWORD child = 0;
    if (!job.start(g_node_exe,
                   L"\"" + g_dir + L"\" burst 1 " + (root_exits ? L"late-then-exit=" : L"late-on-exit=") +
                       std::to_wstring(burst),
                   CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\burst.ready", kReadyTimeoutMs, pid) ||
        !read_pid(g_dir + L"\\burstc.ready", kReadyTimeoutMs, child)) {
        std::fprintf(stderr, "the burst tree did not start\n");
        ++failures;
        release(root);
        return;
    }
    /* Held, so its exit code can be read once the CLI has ended it. */
    const HANDLE child_process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, child);

    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    const std::wstring json = g_dir + L"\\burst.json";
    const HANDLE out = CreateFileW(json.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(out != INVALID_HANDLE_VALUE);
    CHECK(CreatePipe(&read_end, &write_end, &inherited, 0));
    CHECK(SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0));
    DWORD mode = PIPE_NOWAIT; /* fill it: a write that finds no room returns at once */
    CHECK(SetNamedPipeHandleState(write_end, &mode, nullptr, nullptr));
    for (DWORD written = 1; written != 0;) {
        if (!WriteFile(write_end, ".", 1, &written, nullptr)) {
            break;
        }
    }
    mode = PIPE_WAIT; /* and from here on such a write waits */
    CHECK(SetNamedPipeHandleState(write_end, &mode, nullptr, nullptr));

    std::wstring command = L"\"" + cli + L"\" -SIGKILL --allow-terminate --method=terminate --trace --json --tree " +
                           L"--wait=20000 " + std::to_wstring(pid);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = out;
    startup.hStdError = write_end;
    Child killer;
    killer.started = CreateProcessW(cli.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                    nullptr, &startup, &killer.info) != FALSE;
    CHECK(killer.started);
    CloseHandle(write_end);
    CloseHandle(out);
    /* The CLI ends the child first (exit code 1; 3 would be the child's own exit, after 30 s), and the root's burst
       starts only then. */
    DWORD child_code = 0;
    CHECK(child_process != nullptr && WaitForSingleObject(child_process, 25000) == WAIT_OBJECT_0 &&
          GetExitCodeProcess(child_process, &child_code) && child_code == 1);
    if (child_process != nullptr) {
        CloseHandle(child_process);
    }
    DWORD late = 0;
    const bool late_ready =
        killer.started && read_pid(g_dir + L"\\burstl" + std::to_wstring(until) + L".ready", 25000, late);
    CHECK(late_ready);
    if (!late_ready) { /* how far the burst got, and whether the root is still there to go on with it */
        int started = 0;
        for (int i = 0; i < burst; ++i) {
            started += GetFileAttributesW((g_dir + L"\\burstl" + std::to_wstring(i) + L".ready").c_str()) !=
                               INVALID_FILE_ATTRIBUTES
                           ? 1
                           : 0;
        }
        DWORD root_code = 0;
        GetExitCodeProcess(root.info.hProcess, &root_code);
        std::printf("  the child's exit code %lu, %d of %d late processes ready, the root %s %lu\n", child_code,
                    started, burst, root_code == STILL_ACTIVE ? "still running, code" : "exited with", root_code);
    }
    CHECK(killer.started && alive_after(killer.info.hProcess, 0)); /* held: the root isn't ended yet */
    if (root_exits) {
        CHECK(wait_for_exit(root, kExitTimeoutMs) == 0); /* before its turn: not ended by the CLI */
    }
    CloseHandle(read_end);
    long code = -1;
    if (killer.started) {
        code = wait_for_exit(killer, 40000);
        if (code == -1) {
            TerminateProcess(killer.info.hProcess, 1);
        }
        release(killer);
    }
    const std::string text = read_text(json);
    std::printf("-SIGKILL --tree, %d late processes, held until number %d: exit=%ld, %zu bytes of json\n", burst, until,
                code, text.size());
    CHECK(text.find("\"pid\":" + std::to_string(pid) + ",") != std::string::npos);
    if (all_ended) {
        if (code != 0) { /* what kept it from being ok */
            std::printf("  %s\n", text.substr(0, text.find(",\"processes\"")).c_str());
            for (std::size_t at = text.find("{\"ok\":", 1); at != std::string::npos;
                 at = text.find("{\"ok\":", at + 1)) {
                const std::string entry = text.substr(at, text.find('}', at) + 1 - at);
                if (entry.find("{\"ok\":true,") != 0 || entry.find("\"exited\":true") == std::string::npos) {
                    std::printf("  %s\n", entry.c_str());
                }
            }
        }
        CHECK(code == 0 && text.find("{\"ok\":true,") == 0);
        CHECK(text.find("\"pid\":" + std::to_string(late) + ",") != std::string::npos);
        CHECK(job.empties(10000));
    } else {
        CHECK(code == 7 && text.find("{\"ok\":false,") == 0);
        CHECK(text.find("\"status\":\"system\",\"reason\":null,\"win32_error\":1460") != std::string::npos);
    }
    if (failures != failed_before && text.size() < 4000) {
        std::printf("  %s", text.c_str());
    }
    release(root);
}

/* The text for two processes started after the listing, under a root that --force-after ends. */
void late_text_case(const std::wstring& cli) {
    for (const wchar_t* name : {L"lt", L"ltl", L"ltlc"}) {
        DeleteFileW((g_dir + L"\\" + name + L".ready").c_str());
    }
    const Job job;
    Child root;
    DWORD pid = 0;
    if (!job.start(g_node_exe, L"\"" + g_dir + L"\" lt 0 late-on-signal", CREATE_NEW_CONSOLE, root) ||
        !read_pid(g_dir + L"\\lt.ready", kReadyTimeoutMs, pid)) {
        std::fprintf(stderr, "the late text tree did not start\n");
        ++failures;
        release(root);
        return;
    }
    wchar_t system[MAX_PATH] = {0};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring file = g_dir + L"\\late.txt";
    const long code =
        run_cli(std::wstring(system) + L"\\cmd.exe", L"/c \"\"" + cli + L"\" -SIGINT --tree --force-after=5000 " +
                                                         std::to_wstring(pid) + L" > \"" + file + L"\"\"");
    const std::string text = read_text(file);
    std::printf("--tree --force-after with late processes: exit=%ld\n%s", code, text.c_str());
    CHECK(code == 0);
    for (const wchar_t* name : {L"ltl", L"ltlc"}) {
        DWORD late = 0;
        CHECK(read_pid(g_dir + L"\\" + name + L".ready", 1000, late));
        const std::string process = "Process " + std::to_string(late);
        CHECK(text.find(process + " was started during the call by one that was ended: ending it.") !=
              std::string::npos);
        CHECK(text.find(process + " has exited.") != std::string::npos);
        CHECK(text.find(process + " was still running") == std::string::npos);
    }
    CHECK(job.empties(5000));
    release(root);
}

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: wk_cli_tree_test <windows-kill.exe> <wk_tree_node.exe> <scratch dir> "
                             "[32-bit wk_tree_node.exe]\n");
        return 2;
    }
    const std::wstring cli = argv[1];
    g_node_exe = argv[2];
    g_dir = std::wstring(argv[3]) + L"\\tree";
    for (wchar_t& c : g_dir) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    CreateDirectoryW(g_dir.c_str(), nullptr);
    std::setvbuf(stdout, nullptr, _IONBF, 0); /* a test that times out still shows how far it got */

    /* Each part's time: the whole takes some 30 s on a CI runner, and much longer on a machine where starting a
       process is slow (it starts some 300). */
    ULONGLONG since = GetTickCount64();
    const auto took = [&since](const char* part) {
        const ULONGLONG now = GetTickCount64();
        std::printf("[%s: %llu ms]\n", part, now - since);
        since = now;
    };
    library_case();
    tree_case(cli);
    children_case(cli);
    leaf_case(cli);
    took("tree, children, leaf");
    exit_wait_case(cli);
    took("-0 --wait");
    escalate_case(cli);
    took("--escalate");
    for (const Batch mode : {Batch::Exits0, Batch::CtrlCExitLeft, Batch::CtrlCExitEndWait, Batch::CtrlCExitEndNoWait,
                             Batch::IgnoresForced, Batch::Escalated}) {
        batch_case(cli, mode);
    }
    side_by_side_case(cli);
    overlapping_trees_case();
    stuck_shell_case();
    took("batch files");
    force_after_last_send_case();
    took("force after the last send");
    late_children_case(cli, 60, 5, true);
    took("60 late processes");
    late_children_case(cli, 20, 19, true, true);
    took("20 late processes, root exits");
    late_text_case(cli);
    took("late processes' text");
    late_children_case(cli, 150, 135, false); /* the library ends 127 at most */
    took("150 late processes");
    if (argc == 5) {
        x86_case(cli, argv[4]);
        took("32-bit tree");
    } else {
        std::printf("no 32-bit wk_tree_node.exe given: 32-bit tree check skipped\n");
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("process tree test passed\n");
    return 0;
}
