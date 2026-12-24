# PowerShell 7.3+ probe: a clean block, too.
$log = $env:PROBE_LOG
function Wait-Signal {
    process {
        Set-Content "$log.ready" ''
        Start-Sleep 15
        Add-Content $log 'slept to the end'
    }
    clean { Add-Content $log 'clean' }
}
try { Wait-Signal } finally { Add-Content $log 'finally' }
