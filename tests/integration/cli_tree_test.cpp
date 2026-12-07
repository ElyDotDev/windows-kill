/*
 * Process tree test: wk_open_descendants and the CLI's --tree and --children. Windows only.
 *
 * Each case starts a tree of wk_tree_node.exe (root -> child -> grandchild, on one new console):
 *
 *   - wk_open_descendants: the count query, a capacity too small, and the handles, grandchild first;
 *     wk_open_descendants_handle finds the same; wk_close_handles clears the array.
 *   - --tree --wait: all three get exactly one Ctrl+C and exit; the CLI exits 0.
 *   - --children --wait: the child and grandchild get one each, the root none; the CLI exits 0.
 *   - --children on a process without children: exit 3, nothing sent.
 *
 * Usage: wk_cli_tree_test.exe <windows-kill.exe> <wk_tree_node.exe> <scratch dir>
 */
#include <windows.h>

#include <cstdio>
#include <string>

#include "test_support.hpp"
#include "windows_kill.h"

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

/* Lines in <name>.signals: how many signals that node got. */
int signals_of(const std::wstring& name) {
    HANDLE file = CreateFileW((g_dir + L"\\" + name + L".signals").c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    char buffer[256] = {0};
    DWORD read = 0;
    ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr);
    CloseHandle(file);
    int lines = 0;
    for (DWORD i = 0; i < read; ++i) {
        lines += buffer[i] == '\n' ? 1 : 0;
    }
    return lines;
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
bool start_tree(const std::wstring& name, int depth, Tree& tree) {
    tree.size = depth + 1;
    std::wstring node = name;
    for (int i = 0; i < tree.size; ++i, node += L"c") {
        tree.names[i] = node;
        DeleteFileW((g_dir + L"\\" + node + L".ready").c_str());
        DeleteFileW((g_dir + L"\\" + node + L".signals").c_str());
    }
    Child root;
    if (!launch(g_node_exe, L"\"" + g_dir + L"\" " + name + L" " + std::to_wstring(depth), CREATE_NEW_CONSOLE, root)) {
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
        tree.handles[i] = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                      tree.pids[i]);
    }
    Sleep(kSettleMs);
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
    CHECK(wk_open_descendants(tree.pids[0], handles, 1, &count, nullptr) == WK_ERR_INVALID_ARGUMENT);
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

    /* The grandchild has no children. */
    CHECK(wk_open_descendants(tree.pids[2], handles, 4, &count, &unopened) == WK_OK);
    CHECK(count == 0);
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
    const long code = run_cli(cli, L"-SIGINT --children " + std::to_wstring(tree.pids[0]) + L" --wait=10000");
    std::printf("--children exit=%ld signals root=%d child=%d grandchild=%d\n", code, signals_of(tree.names[0]),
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
    const long code = run_cli(cli, L"-SIGINT --children " + std::to_wstring(tree.pids[0]));
    std::printf("--children on a leaf exit=%ld signals=%d\n", code, signals_of(tree.names[0]));
    CHECK(code == 3);
    CHECK(signals_of(tree.names[0]) == 0);
    CHECK(alive_after(tree.handles[0], 0));
    end_tree(tree);
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    if (argc != 4) {
        std::fprintf(stderr, "usage: wk_cli_tree_test <windows-kill.exe> <wk_tree_node.exe> <scratch dir>\n");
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

    library_case();
    tree_case(cli);
    children_case(cli);
    leaf_case(cli);

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("process tree test passed\n");
    return 0;
}
