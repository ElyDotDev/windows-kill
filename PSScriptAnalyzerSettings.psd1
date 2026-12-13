# PSScriptAnalyzer for the PowerShell (scripts/check.sh and CI's powershell job; scripts/format.sh formats with
# Invoke-Formatter and these settings). The module runs on Windows PowerShell 5.1 and PowerShell 7: syntax
# either lacks is an error.
@{
    Severity     = @('Error', 'Warning')
    ExcludeRules = @(
        # Deliberate: best-effort cleanup (a process that exits between the check and Kill()), commented.
        'PSAvoidUsingEmptyCatchBlock',
        # Script parameters used inside nested functions, which the rule doesn't follow.
        'PSReviewUnusedParameter',
        # Invoke-WebRequest with its URL positional.
        'PSUseCmdletCorrectly',
        # Test helpers that start processes; the module's own cmdlet supports -WhatIf and -Confirm.
        'PSUseShouldProcessForStateChangingFunctions'
    )
    Rules        = @{
        PSUseCompatibleSyntax      = @{
            Enable         = $true
            TargetVersions = @('5.1', '7.0')
        }
        PSPlaceOpenBrace           = @{ Enable = $true; OnSameLine = $true; NewLineAfter = $true; IgnoreOneLineBlock = $true }
        PSPlaceCloseBrace          = @{ Enable = $true; NewLineAfter = $false; IgnoreOneLineBlock = $true; NoEmptyLineBefore = $false }
        PSUseConsistentIndentation = @{ Enable = $true; IndentationSize = 4; Kind = 'space'; PipelineIndentation = 'IncreaseIndentationForFirstPipeline' }
        PSUseConsistentWhitespace  = @{
            Enable          = $true
            CheckOpenBrace  = $true
            CheckOpenParen  = $true
            CheckOperator   = $false
            CheckSeparator  = $true
            CheckInnerBrace = $true
            CheckPipe       = $true
        }
        PSAlignAssignmentStatement = @{ Enable = $false }
    }
}
