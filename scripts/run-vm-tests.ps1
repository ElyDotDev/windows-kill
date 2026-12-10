<#

Runs the Windows integration and unit tests from a folder holding the built binaries.

It runs the tests CTest registers (same arguments, same pass rules), plus x86 runs when the x86 binaries are there. Each test is

run here, so use an interactive desktop session: the console tests send real Ctrl events.



Usage (in the folder with the binaries, or pass -Dir):

  powershell -ExecutionPolicy Bypass -File run-vm-tests.ps1 -Dir C:\wk

Results: <Dir>\test-results.txt (one line per test, then CTEST DONE).

#>

param([string]$Dir = "C:\wk")

$ErrorActionPreference = "Continue"

$scratch = Join-Path $Dir "test-scratch"

New-Item -ItemType Directory -Force $scratch | Out-Null

$results = @()

function Run-Test($name, $exe, [string[]]$testArgs, $regex) {

    $exePath = Join-Path $Dir $exe

    $out = & $exePath @testArgs 2>&1 | Out-String

    $code = $LASTEXITCODE

    if ($regex) { $ok = $out -match $regex } else { $ok = ($code -eq 0) }

    $status = if ($ok) { "PASS" } else { "FAIL" }

    Set-Content -Path (Join-Path $Dir "test-out-$name.txt") -Value $out

    return "$name`: $status (exit $code)"

}

$results += Run-Test "unit_tests" "wk_unit_tests.exe" @() $null

$results += Run-Test "cpp_wrapper" "wk_cpp_wrapper_test.exe" @() $null
$results += Run-Test "cli_help" "windows-kill.exe" @("-h") $null

$results += Run-Test "cli_list" "windows-kill.exe" @("-l") $null

$results += Run-Test "cli_no_arguments" "windows-kill.exe" @() "Not enough argument"

$results += Run-Test "cli_bad_signal" "windows-kill.exe" @("-SIGFOO", "1236") "Signal type -SIGFOO not supported"

$results += Run-Test "cli_bad_method" "windows-kill.exe" @("--method=bogus", "-SIGINT", "1236") "Unknown method in --method=bogus"

$results += Run-Test "cli_zero_pid" "windows-kill.exe" @("-SIGINT", "0") "Invalid pid: 0"
$results += Run-Test "cli_unaligned_pid" "windows-kill.exe" @("-SIGINT", "1233") "never has its two low bits set"

$results += Run-Test "cli_signal_without_pid" "windows-kill.exe" @("-SIGINT") "Not enough argument"

$results += Run-Test "cli_negative_wait" "windows-kill.exe" @("-SIGTERM", "1236", "--wait=-1") "Invalid --wait=-1"
$results += Run-Test "cli_zero_close_end" "windows-kill.exe" @("-SIGCLOSE", "1236", "--close-ends-process=0") "Invalid --close-ends-process=0"
$results += Run-Test "cli_close_end_needs_sigclose" "windows-kill.exe" @("-SIGINT", "1236", "--close-ends-process") "applies to -SIGCLOSE only"

$results += Run-Test "ctrl_routine_probe" "wk_ctrl_routine_probe.exe" @() $null
if (Test-Path (Join-Path $Dir "wk_ctrl_routine_probe_x86.exe")) {
    $results += Run-Test "ctrl_routine_probe_x86" "wk_ctrl_routine_probe_x86.exe" @() $null
}

$results += Run-Test "helper_attach" "wk_helper_attach_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null

# A 32-bit target of this 64-bit test: KERNEL32_LOOKUP goes through wk-helper-x86.exe.
if (Test-Path (Join-Path $Dir "wk_ctrl_child_x86.exe")) {
    $results += Run-Test "helper_attach_x86" "wk_helper_attach_test.exe" @((Join-Path $Dir "wk_ctrl_child_x86.exe"), $scratch) $null
}

$results += Run-Test "launch_styles" "wk_launch_test.exe" @((Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null

$results += Run-Test "gui_refusal" "wk_gui_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null

# The 32-bit test against the 64-bit children: a 32-bit caller can't reach a 64-bit console app's close
# handler, and must say so (NOT_SUPPORTED). It sits in x86\ with the 32-bit library and helper.
if (Test-Path (Join-Path $Dir "x86\wk_gui_test.exe")) {
    $results += Run-Test "gui_x86" "x86\wk_gui_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null
}

$results += Run-Test "cli_wait" "wk_cli_wait_test.exe" @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_gui_child.exe"), $scratch) $null

$results += Run-Test "sibling" "wk_sibling_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch) $null

$results += Run-Test "sibling_break_all" "wk_sibling_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch, "all") $null

$results += Run-Test "sibling_break_group" "wk_sibling_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch, "group") $null

$results += Run-Test "cli_break_group" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "group") $null

$results += Run-Test "cli_break_none" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "none") $null

$results += Run-Test "cli_break_refused" "wk_cli_break_test.exe" @((Join-Path $Dir "wk_sibling_host.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), (Join-Path $Dir "windows-kill.exe"), $scratch, "refused") $null

$results += Run-Test "cli_single" "wk_cli_single_test.exe" @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_ctrl_child.exe"), $scratch) $null

$treeArgs = @((Join-Path $Dir "windows-kill.exe"), (Join-Path $Dir "wk_tree_node.exe"), $scratch)
if (Test-Path (Join-Path $Dir "wk_tree_node_x86.exe")) { $treeArgs += (Join-Path $Dir "wk_tree_node_x86.exe") }
$results += Run-Test "cli_tree" "wk_cli_tree_test.exe" $treeArgs $null

$results += Run-Test "send_wait" "wk_send_wait_test.exe" @((Join-Path $Dir "wk_gui_child.exe"), (Join-Path $Dir "wk_tree_node.exe"), $scratch) $null

$results | Set-Content -Path (Join-Path $Dir "test-results.txt")

Add-Content -Path (Join-Path $Dir "test-results.txt") -Value "CTEST DONE"

$results

