# Windows PowerShell 5.1 probe.
$log = $env:PROBE_LOG
try {
    Set-Content "$log.ready" ''
    Start-Sleep 15
    Add-Content $log 'slept to the end'
} finally {
    Add-Content $log 'finally'
}
