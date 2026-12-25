# What --tree reaches in a tree started from Git Bash, as README.md and docs/recipes.md describe it. bash starts a
# native program itself, and one behind `sh -c` (an MSYS program, as npm's and python3's wrappers are). The MSYS
# program's Windows parent, the bash.exe that bash forked to start it, exits once it has, so a tree send from bash
# finds the first program and misses the second; one from sh.exe's own Windows PID finds it.
# Usage: git_bash_tree.ps1 <windows-kill.exe> <wk_tree_node.exe>. Exit code: the failures; 77 without Git Bash.
param([Parameter(Mandatory)] [string] $Cli, [Parameter(Mandatory)] [string] $Node)

$bash = Join-Path $env:ProgramFiles 'Git\usr\bin\bash.exe'
if (-not (Test-Path $bash)) { "skipped: no Git Bash at $bash"; exit 77 }
$dir = Join-Path ([IO.Path]::GetTempPath()) ('wk-git-bash-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory $dir | Out-Null
$d = $dir -replace '\\', '/'
# Each wk_tree_node writes <name>.ready with its PID, a line to <name>.signals per signal, and exits by itself after
# 30 s; sh's Windows PID is read once its program runs, since exec changes it.
$script = @'
# Git's own sh and cat: from an MSYS2 shell (CI's MinGW job), MSYS2's come first on PATH, and its cat can't read Git's /proc.
PATH="/usr/bin:$PATH"
d="$1"; n="$2"
"$n" "$d" direct 0 &
sh -c '"$1" "$2" wrapped 0; :' sh "$n" "$d" &
w=$!
while [ ! -e "$d/wrapped.ready" ]; do sleep 0.1; done
cat /proc/$w/winpid > "$d/wrapper.winpid"
wait
'@
Set-Content -Path "$dir/tree.sh" -Value ($script -replace "`r", '') -NoNewline
# Start-Process joins its arguments with spaces, so each is quoted: a path may have spaces in it.
$arguments = @("$d/tree.sh", $d, ((Resolve-Path $Node).Path -replace '\\', '/')) | ForEach-Object { "`"$_`"" }
$root = Start-Process -FilePath $bash -ArgumentList ($arguments -join ' ') -PassThru -WindowStyle Hidden
$read = { param($name) if (Test-Path "$dir/$name") { "$(Get-Content "$dir/$name")".Trim() } else { '' } }
for ($i = 0; $i -lt 300 -and -not ((& $read 'direct.ready') -and (& $read 'wrapper.winpid')); $i++) {
    Start-Sleep -Milliseconds 100
}
$direct = [int](& $read 'direct.ready'); $wrapped = [int](& $read 'wrapped.ready'); $wrapper = [int](& $read 'wrapper.winpid')
"bash $($root.Id), its native child $direct, sh.exe $wrapper, sh's native child $wrapped"
# Held from here, so the clean-up at the end can't hit a process that got a reused PID.
$held = @($root) + @($direct, $wrapped, $wrapper | Where-Object { $_ } | ForEach-Object {
        $x = Get-Process -Id $_ -ErrorAction SilentlyContinue
        if ($x -and $x.StartTime -ge $root.StartTime) { $null = $x.Handle; $x } })
$failures = 0
if (-not ($direct -and $wrapped -and $wrapper)) { 'FAIL: the tree did not start, or sh.exe''s Windows PID was not read, within 30 s'; $failures++ }
else {
    # The PIDs a tree send from $p reached; its JSON line goes to the output.
    $tree = { param($p) $j = (& $Cli -SIGINT --tree --json $p 2>$null) -join ''; "  $j"; @(($j | ConvertFrom-Json).processes.pid) }
    $fromBash = & $tree $root.Id
    $fromBash[0]
    if ($fromBash -notcontains $direct) { 'FAIL: --tree from bash missed the native program bash started'; $failures++ }
    if ($fromBash -contains $wrapped) {
        'FAIL: --tree from bash reached the program behind sh: README.md and docs/recipes.md say it is missed'; $failures++
    }
    $fromSh = & $tree $wrapper
    $fromSh[0]
    if ($fromSh -notcontains $wrapped) { 'FAIL: --tree from sh.exe missed its program'; $failures++ }
    for ($i = 0; $i -lt 50 -and -not ((& $read 'direct.signals') -and (& $read 'wrapped.signals')); $i++) {
        Start-Sleep -Milliseconds 100
    }
    if (-not (& $read 'direct.signals')) { 'FAIL: the native program bash started got no Ctrl+C'; $failures++ }
    if (-not (& $read 'wrapped.signals')) { 'FAIL: the program behind sh got no Ctrl+C'; $failures++ }
}
# The nodes end by themselves within 30 s, and bash and sh with them; this only ends them sooner.
foreach ($p in $held) { if (-not $p.HasExited) { try { $p.Kill() } catch { } } }
"$failures failed"
exit $failures
