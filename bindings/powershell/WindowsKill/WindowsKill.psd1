@{
    RootModule           = 'WindowsKill.psm1'
    ModuleVersion        = '4.0.0'
    GUID                 = '1abe1a9e-565c-4660-beab-0bca57374b41'
    Author               = 'Alireza (Ely) Dabirinejad (ElyDotDev)'
    CompanyName          = 'ElyDotDev'
    Copyright            = 'Copyright (c) 2017-2026 Alireza (Ely) Dabirinejad (ElyDotDev). MIT License.'
    Description          = 'Send Ctrl+C, Ctrl+Break, a console close or a window close to a Windows process or process tree, wait for it to exit, and end it if it has not. A graceful alternative to Stop-Process.'
    PowerShellVersion    = '5.1'
    CompatiblePSEditions = @('Desktop', 'Core')
    FunctionsToExport    = @('Send-ProcessSignal', 'Send-ServiceStop', 'Test-Process', 'Get-ProcessSignalExplanation')
    CmdletsToExport      = @()
    VariablesToExport    = @()
    AliasesToExport      = @()
    PrivateData          = @{
        PSData = @{
            Prerelease   = 'beta25'
            Tags         = @('Windows', 'signal', 'Ctrl-C', 'CtrlC', 'Ctrl-Break', 'SIGINT', 'SIGTERM', 'kill', 'process', 'process-tree', 'taskkill', 'terminate', 'graceful', 'graceful-shutdown', 'GenerateConsoleCtrlEvent', 'PSEdition_Desktop', 'PSEdition_Core')
            LicenseUri   = 'https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.25/LICENSE'
            ProjectUri   = 'https://github.com/ElyDotDev/windows-kill'
            ReleaseNotes = 'https://github.com/ElyDotDev/windows-kill/blob/v4.0.0-beta.25/CHANGELOG.md'
        }
    }
}
